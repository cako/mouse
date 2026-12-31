#include "family_lookup.hpp"

#include "crossref.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QThreadPool>
#include <QTimer>
#include <QUrlQuery>
#include <algorithm>
#include <utility>

namespace mouse {

namespace {

constexpr int kIdsPerRequest = 50;
constexpr int kTransferTimeoutMs = 20000;
constexpr const char* kSelectFields =
    "id,doi,title,publication_year,authorships,abstract_inverted_index,cited_by_count,"
    "referenced_works";

[[nodiscard]] QString short_id(const QString& openalex_url) {
    return openalex_url.section(QLatin1Char('/'), -1);
}

[[nodiscard]] QString author_line(const std::vector<AuthorName>& authors) {
    constexpr std::size_t kShown = 4;
    QStringList names;
    for (std::size_t i = 0; i < std::min(authors.size(), kShown); ++i) {
        const QString last = authors[i].last_name.trimmed();
        names.append(last.isEmpty() ? authors[i].first_name.trimmed() : last);
    }
    QString line = names.join(QStringLiteral(", "));
    if (authors.size() > kShown) {
        line += QStringLiteral(" et al.");
    }
    return line;
}

/// Letters, digits and hyphens only: OpenAlex filters give other punctuation a meaning.
[[nodiscard]] QString searchable_title(const QString& title) {
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    static const QRegularExpression punctuation(QStringLiteral("[^\\p{L}\\p{N}\\- ]"));
    QString plain = title;
    plain.replace(tags, QStringLiteral(" ")).replace(punctuation, QStringLiteral(" "));
    return plain.simplified();
}

[[nodiscard]] const OpenAlexWork* best_title_match(const OpenAlexWorkList& list,
                                                   const FamilyPaper& wanted) {
    const QString key = family_title_key(wanted.title);
    const OpenAlexWork* best = nullptr;
    for (const OpenAlexWork& work : list.works) {
        const bool year_ok = !wanted.year || !work.paper.year ||
                             std::abs(*wanted.year - *work.paper.year) <= 2;
        if (year_ok && family_title_key(work.paper.title) == key &&
            (best == nullptr || work.paper.cited_by_count > best->paper.cited_by_count)) {
            best = &work;
        }
    }
    return best;
}

}  // namespace

std::expected<OpenAlexWorkList, QString> parse_openalex_work_list(const QByteArray& json) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject() ||
        !doc.object().value(QStringLiteral("results")).isArray()) {
        return std::unexpected(QStringLiteral("OpenAlex sent an answer Mouse could not read."));
    }
    OpenAlexWorkList list;
    const QJsonObject root = doc.object();
    list.total =
        root.value(QStringLiteral("meta")).toObject().value(QStringLiteral("count")).toInt();
    for (const QJsonValue& value : root.value(QStringLiteral("results")).toArray()) {
        const QJsonObject o = value.toObject();
        const auto meta =
            parse_openalex_work_json(QJsonDocument(o).toJson(QJsonDocument::Compact));
        OpenAlexWork work;
        work.paper.index_id = short_id(o.value(QStringLiteral("id")).toString());
        if (!meta || work.paper.index_id.isEmpty() || meta->title.isEmpty()) {
            continue;
        }
        work.paper.title = meta->title;
        work.paper.authors = author_line(meta->authors);
        work.paper.year = meta->year;
        work.paper.doi = meta->doi;
        work.paper.abstract_text = meta->abstract_text;
        work.paper.in_library = false;
        work.paper.cited_by_count = o.value(QStringLiteral("cited_by_count")).toInt();
        for (const QJsonValue& ref : o.value(QStringLiteral("referenced_works")).toArray()) {
            work.reference_ids.append(short_id(ref.toString()));
        }
        list.works.push_back(std::move(work));
    }
    return list;
}

QString FamilyLookup::refusal_message(int retry_after_s) {
    constexpr int kLongWaitS = 15 * 60;
    if (retry_after_s < kLongWaitS) {
        return QStringLiteral("OpenAlex is refusing free requests for now. Try again later.");
    }
    const QDateTime now = QDateTime::currentDateTime();
    const QDateTime again = now.addSecs(retry_after_s);
    const QString day = again.date() == now.date() ? QString() : QStringLiteral(" tomorrow");
    return QStringLiteral("OpenAlex's free daily limit is used up. Try again%1 after %2.")
        .arg(day, again.toString(QStringLiteral("HH:mm")));
}

FamilyLookup::FamilyLookup(QObject* parent) : QObject(parent), network_(this) {
    parse_pool_ = new QThreadPool(this);
    parse_pool_->setMaxThreadCount(1);
}

FamilyLookup::~FamilyLookup() {
    cancel();
    parse_pool_->waitForDone();
}

void FamilyLookup::set_endpoint_for_test(const QUrl& endpoint, int request_gap_ms) {
    endpoint_ = endpoint;
    request_gap_ms_ = request_gap_ms;
}

void FamilyLookup::cancel() {
    ++generation_;
    running_ = false;
    if (!reply_.isNull()) {
        disconnect(reply_, nullptr, this, nullptr);
        reply_->abort();
        reply_->deleteLater();
        reply_.clear();
    }
}

void FamilyLookup::begin(const QString& subject_id, FamilyDirection direction) {
    cancel();
    running_ = true;
    subject_index_id_.clear();
    record_ = {};
    record_.subject_id = subject_id;
    record_.direction = direction;
}

void FamilyLookup::start(const FamilyPaper& subject, FamilyDirection direction) {
    begin(subject.id, direction);
    subject_ = subject;
    emit progress(QStringLiteral("Finding this paper in OpenAlex..."));
    if (!subject_.index_id.isEmpty()) {
        request(QStringLiteral("openalex:") + subject_.index_id, 1, false,
                [this](const OpenAlexWorkList& list) {
                    if (list.works.empty()) {
                        fail(QStringLiteral("OpenAlex no longer has this paper."));
                    } else {
                        subject_found(list.works.front());
                    }
                });
    } else if (!normalize_doi(subject_.doi).isEmpty()) {
        find_subject_by_doi();
    } else {
        find_subject_by_title();
    }
}

void FamilyLookup::start_titles(const QString& subject_id, std::vector<FamilyPaper> references) {
    begin(subject_id, FamilyDirection::Ancestors);
    titles_ = std::move(references);
    if (titles_.size() > kMaxTitleLookups) {
        titles_.resize(kMaxTitleLookups);
    }
    fetch_title(0);
}

void FamilyLookup::find_subject_by_doi() {
    request(QStringLiteral("doi:") + normalize_doi(subject_.doi), 5, false,
            [this](const OpenAlexWorkList& list) {
                if (list.works.empty()) {
                    find_subject_by_title();
                } else {
                    subject_found(list.works.front());
                }
            });
}

void FamilyLookup::find_subject_by_title() {
    const QString title = searchable_title(subject_.title);
    if (title.isEmpty()) {
        fail(QStringLiteral("This paper has no title or DOI to look up."));
        return;
    }
    request(QStringLiteral("title.search:") + title, 25, false,
            [this](const OpenAlexWorkList& list) {
                if (const OpenAlexWork* match = best_title_match(list, subject_)) {
                    subject_found(*match);
                } else {
                    fail(QStringLiteral("OpenAlex does not have this paper."));
                }
            });
}

void FamilyLookup::subject_found(const OpenAlexWork& work) {
    subject_index_id_ = work.paper.index_id;
    if (record_.direction == FamilyDirection::Descendants) {
        fetch_cited_by();
    } else if (work.reference_ids.isEmpty()) {
        fail(QStringLiteral("OpenAlex has no reference list for this paper."));
    } else {
        record_.total = static_cast<int>(work.reference_ids.size());
        fetch_references(work.reference_ids.first(
            std::min<qsizetype>(work.reference_ids.size(), kMaxReferences)));
    }
}

void FamilyLookup::fetch_references(QStringList remaining_ids) {
    if (remaining_ids.isEmpty()) {
        finish();
        return;
    }
    emit progress(QStringLiteral("Fetching the papers it cites..."));
    const qsizetype count = std::min<qsizetype>(remaining_ids.size(), kIdsPerRequest);
    const QString ids = remaining_ids.first(count).join(QLatin1Char('|'));
    remaining_ids.remove(0, count);
    request(QStringLiteral("openalex:") + ids, kIdsPerRequest, false,
            [this, remaining_ids](const OpenAlexWorkList& list) {
                for (const OpenAlexWork& work : list.works) {
                    record_.papers.push_back(work.paper);
                }
                fetch_references(remaining_ids);
            });
}

void FamilyLookup::fetch_title(std::size_t index) {
    if (index >= titles_.size()) {
        finish();
        return;
    }
    emit progress(
        QStringLiteral("Looking up reference %1 of %2...").arg(index + 1).arg(titles_.size()));
    record_.tried.append(titles_[index].id);
    const QString title = searchable_title(titles_[index].title);
    if (title.isEmpty()) {
        fetch_title(index + 1);
        return;
    }
    request(QStringLiteral("title.search:") + title, 25, false,
            [this, index](const OpenAlexWorkList& list) {
                if (const OpenAlexWork* match = best_title_match(list, titles_[index])) {
                    record_.papers.push_back(match->paper);
                    record_.papers.back().id = titles_[index].id;
                }
                fetch_title(index + 1);
            });
}

void FamilyLookup::fetch_cited_by() {
    emit progress(QStringLiteral("Fetching the papers that cite it..."));
    request(QStringLiteral("cites:") + subject_index_id_, kMaxCitedBy, true,
            [this](const OpenAlexWorkList& list) {
                record_.total = list.total;
                for (const OpenAlexWork& work : list.works) {
                    record_.papers.push_back(work.paper);
                }
                finish();
            });
}

void FamilyLookup::finish() {
    running_ = false;
    record_.fetched_at = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    emit finished(record_);
}

void FamilyLookup::fail(const QString& message) {
    running_ = false;
    emit failed(message);
}

void FamilyLookup::request(const QString& filter,
                           int per_page,
                           bool most_cited_first,
                           Handler handler) {
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("filter"),
                       QString::fromLatin1(QUrl::toPercentEncoding(filter)));
    query.addQueryItem(QStringLiteral("per-page"), QString::number(per_page));
    query.addQueryItem(QStringLiteral("select"), QString::fromLatin1(kSelectFields));
    if (most_cited_first) {
        query.addQueryItem(QStringLiteral("sort"), QStringLiteral("cited_by_count:desc"));
    }
    QUrl url = endpoint_;
    url.setQuery(query);

    const std::uint64_t generation = generation_;
    const qint64 waited = since_last_request_.isValid() ? since_last_request_.elapsed()
                                                        : request_gap_ms_;
    const int delay = static_cast<int>(std::max<qint64>(0, request_gap_ms_ - waited));
    QTimer::singleShot(delay, this, [this, url, generation, handler = std::move(handler)]() {
        if (generation == generation_) {
            send(url, handler);
        }
    });
}

void FamilyLookup::send(const QUrl& url, Handler handler) {
    since_last_request_.start();
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(kUserAgent));
    req.setTransferTimeout(kTransferTimeoutMs);
    QNetworkReply* reply = network_.get(req);
    reply_ = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, handler = std::move(handler)]() {
        reply->deleteLater();
        reply_.clear();
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 429 || status == 401 || status == 403) {
            fail(refusal_message(reply->rawHeader("Retry-After").toInt()));
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            fail(status > 0 ? QStringLiteral("OpenAlex answered with error %1.").arg(status)
                            : QStringLiteral("Could not reach OpenAlex."));
            return;
        }

        const QByteArray body = reply->readAll();
        const std::uint64_t generation = generation_;
        const QPointer<FamilyLookup> self(this);
        parse_pool_->start([body, generation, self, handler]() {
            auto parsed = parse_openalex_work_list(body);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [generation, self, handler, parsed = std::move(parsed)]() {
                    if (self.isNull() || self->generation_ != generation) {
                        return;
                    }
                    if (parsed) {
                        handler(*parsed);
                    } else {
                        self->fail(parsed.error());
                    }
                },
                Qt::QueuedConnection);
        });
    });
}

}  // namespace mouse
