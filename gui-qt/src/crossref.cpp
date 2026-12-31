#include "crossref.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>
#include <QXmlStreamReader>
#include <algorithm>
#include <utility>
#include <vector>

namespace mouse {

namespace {

[[nodiscard]] QString json_scalar_string(const QJsonValue& val) {
    if (val.isString()) {
        return val.toString().simplified();
    }
    if (val.isDouble()) {
        const double d = val.toDouble();
        const auto i = static_cast<long long>(d);
        if (static_cast<double>(i) == d) {
            return QString::number(i);
        }
        return QString::number(d);
    }
    return {};
}

[[nodiscard]] QString first_json_string(const QJsonObject& obj, const char* key) {
    const QJsonValue val = obj.value(QLatin1StringView(key));
    if (val.isString() || val.isDouble()) {
        return json_scalar_string(val);
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        if (!arr.isEmpty()) {
            return json_scalar_string(arr.first());
        }
    }
    return {};
}

[[nodiscard]] QString map_document_type(const QString& raw_type) {
    const QString t = raw_type.trimmed().toLower();
    if (t == QStringLiteral("journal-article") || t == QStringLiteral("journal_article") ||
        t == QStringLiteral("journalarticle") || t == QStringLiteral("article") ||
        t == QStringLiteral("article-journal") || t == QStringLiteral("review")) {
        return QStringLiteral("journal_article");
    }
    if (t == QStringLiteral("proceedings-article") || t == QStringLiteral("conference-paper") ||
        t == QStringLiteral("conference_paper") || t == QStringLiteral("conferencepaper") ||
        t == QStringLiteral("conferenceproceeding") ||
        t == QStringLiteral("conference_proceedings") || t == QStringLiteral("paper-conference") ||
        t == QStringLiteral("conference")) {
        return QStringLiteral("conference_proceedings");
    }
    if (t == QStringLiteral("book-chapter") || t == QStringLiteral("book_chapter") ||
        t == QStringLiteral("bookchapter") || t == QStringLiteral("chapter")) {
        return QStringLiteral("book_chapter");
    }
    if (t == QStringLiteral("book") || t == QStringLiteral("monograph") ||
        t == QStringLiteral("edited-book")) {
        return QStringLiteral("book");
    }
    if (t == QStringLiteral("dissertation") || t == QStringLiteral("thesis")) {
        return QStringLiteral("thesis");
    }
    if (t == QStringLiteral("report")) {
        return QStringLiteral("report");
    }
    if (t == QStringLiteral("posted-content") || t == QStringLiteral("preprint")) {
        return QStringLiteral("preprint");
    }
    if (t == QStringLiteral("dataset")) {
        return QStringLiteral("dataset");
    }
    return QStringLiteral("document");
}

[[nodiscard]] std::optional<int> json_int_part(const QJsonValue& val) {
    if (val.isDouble()) {
        const int v = val.toInt();
        if (v > 0) {
            return v;
        }
    } else if (val.isString()) {
        bool ok = false;
        const int v = val.toString().trimmed().toInt(&ok);
        if (ok && v > 0) {
            return v;
        }
    }
    return std::nullopt;
}

void extract_date_parts(const QJsonObject& msg,
                        std::optional<int>& out_year,
                        QString& out_pub_date) {
    constexpr const char* kKeys[] = {
        "published-print",
        "published-online",
        "issued",
        "created",
    };
    for (const char* key : kKeys) {
        const QJsonValue v = msg.value(QLatin1StringView(key));
        if (!v.isObject()) {
            continue;
        }
        const QJsonArray outer = v.toObject().value(QStringLiteral("date-parts")).toArray();
        if (outer.isEmpty() || !outer.first().isArray()) {
            continue;
        }
        const QJsonArray parts = outer.first().toArray();
        if (parts.isEmpty()) {
            continue;
        }
        const auto year = json_int_part(parts[0]);
        if (!year.has_value()) {
            continue;
        }
        out_year = *year;
        const auto month = parts.size() >= 2 ? json_int_part(parts[1]) : std::nullopt;
        const auto day = parts.size() >= 3 ? json_int_part(parts[2]) : std::nullopt;
        if (month.has_value() && day.has_value()) {
            out_pub_date = QStringLiteral("%1-%2-%3")
                               .arg(*year, 4, 10, QLatin1Char('0'))
                               .arg(*month, 2, 10, QLatin1Char('0'))
                               .arg(*day, 2, 10, QLatin1Char('0'));
        } else if (month.has_value()) {
            out_pub_date = QStringLiteral("%1-%2")
                               .arg(*year, 4, 10, QLatin1Char('0'))
                               .arg(*month, 2, 10, QLatin1Char('0'));
        } else {
            out_pub_date = QString::number(*year);
        }
        return;
    }
}

[[nodiscard]] QString strip_html_entities(QString raw) {
    if (raw.isEmpty()) {
        return {};
    }
    static const QRegularExpression tag_re(QStringLiteral("<[^>]+>"));
    raw.remove(tag_re);
    raw.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    raw.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    raw.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    raw.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    raw.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    raw.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return raw.simplified();
}

[[nodiscard]] AuthorName split_author_name(const QString& raw_name) {
    const QString clean = raw_name.simplified();
    if (clean.isEmpty()) {
        return {};
    }
    const qsizetype comma_idx = clean.indexOf(QLatin1Char(','));
    if (comma_idx > 0) {
        return AuthorName{
            .first_name = clean.mid(comma_idx + 1).trimmed(),
            .last_name = clean.left(comma_idx).trimmed(),
        };
    }
    const qsizetype space_idx = clean.lastIndexOf(QLatin1Char(' '));
    if (space_idx > 0) {
        return AuthorName{
            .first_name = clean.left(space_idx).trimmed(),
            .last_name = clean.mid(space_idx + 1).trimmed(),
        };
    }
    return AuthorName{
        .first_name = {},
        .last_name = clean,
    };
}

[[nodiscard]] QString format_page_range(const QString& first_page, const QString& last_page) {
    const QString first = first_page.simplified();
    const QString last = last_page.simplified();
    if (!first.isEmpty() && !last.isEmpty()) {
        return (first == last) ? first : (first + QLatin1Char('-') + last);
    }
    return !first.isEmpty() ? first : last;
}

[[nodiscard]] std::optional<int> parse_year_prefix(const QString& date_str) {
    const QString clean = date_str.trimmed();
    if (clean.size() < 4) {
        return std::nullopt;
    }
    bool ok = false;
    const int y = clean.left(4).toInt(&ok);
    if (ok && y >= 1800 && y <= 2100) {
        return y;
    }
    return std::nullopt;
}

}  // namespace

QString normalize_doi(const QString& raw) {
    QString s = raw.trimmed();
    static constexpr const char* kPrefixes[] = {
        "https://doi.org/",
        "http://doi.org/",
        "https://dx.doi.org/",
        "http://dx.doi.org/",
        "doi:",
    };
    bool stripped = true;
    while (stripped) {
        stripped = false;
        for (const char* prefix : kPrefixes) {
            const QLatin1StringView p(prefix);
            if (s.startsWith(p, Qt::CaseInsensitive)) {
                s = s.mid(p.size()).trimmed();
                stripped = true;
                break;
            }
        }
    }
    while (!s.isEmpty() && (s.back() == QLatin1Char('.') || s.back().isSpace())) {
        s.chop(1);
    }
    return s;
}

bool is_valid_doi(const QString& normalized_doi) {
    static const QRegularExpression doi_re(QStringLiteral(R"(^10\.\d{4,9}/\S+$)"));
    return doi_re.match(normalized_doi).hasMatch();
}

QString normalize_arxiv_id(const QString& raw) {
    QString s = raw.trimmed();
    static constexpr const char* kPrefixes[] = {
        "https://arxiv.org/abs/",
        "http://arxiv.org/abs/",
        "https://arxiv.org/pdf/",
        "http://arxiv.org/pdf/",
        "arxiv:",
    };
    bool stripped = true;
    while (stripped) {
        stripped = false;
        for (const char* prefix : kPrefixes) {
            const QLatin1StringView p(prefix);
            if (s.startsWith(p, Qt::CaseInsensitive)) {
                s = s.mid(p.size()).trimmed();
                stripped = true;
                break;
            }
        }
    }
    while (!s.isEmpty() && (s.back() == QLatin1Char('.') || s.back().isSpace())) {
        s.chop(1);
    }
    if (s.endsWith(QLatin1StringView(".pdf"), Qt::CaseInsensitive)) {
        s.chop(4);
    }
    while (!s.isEmpty() && (s.back() == QLatin1Char('.') || s.back().isSpace())) {
        s.chop(1);
    }
    return s;
}

bool is_valid_arxiv_id(const QString& normalized_arxiv_id) {
    static const QRegularExpression arxiv_re(
        QStringLiteral(R"(^(?:\d{4}\.\d{4,5}(?:v\d+)?|[a-z-]+(?:\.[A-Z]{2})?/\d{7}(?:v\d+)?)$)"));
    return arxiv_re.match(normalized_arxiv_id).hasMatch();
}

bool is_valid_isbn10(const QString& digits) {
    if (digits.size() != 10) {
        return false;
    }
    int sum = 0;
    for (int i = 0; i < 10; ++i) {
        const QChar ch = digits.at(i);
        int val = 0;
        if (i < 9) {
            if (!ch.isDigit()) {
                return false;
            }
            val = ch.digitValue();
        } else if (ch.isDigit()) {
            val = ch.digitValue();
        } else if (ch == QLatin1Char('X') || ch == QLatin1Char('x')) {
            val = 10;
        } else {
            return false;
        }
        sum += (10 - i) * val;
    }
    return (sum % 11) == 0;
}

bool is_valid_isbn13(const QString& digits) {
    if (digits.size() != 13 ||
        (!digits.startsWith(QStringLiteral("978")) && !digits.startsWith(QStringLiteral("979")))) {
        return false;
    }
    int sum = 0;
    for (int i = 0; i < 13; ++i) {
        const QChar ch = digits.at(i);
        if (!ch.isDigit()) {
            return false;
        }
        const int d = ch.digitValue();
        const int weight = (i % 2 == 0) ? 1 : 3;
        sum += weight * d;
    }
    return (sum % 10) == 0;
}

QString isbn10_to_isbn13(const QString& isbn10) {
    QString clean;
    clean.reserve(10);
    for (const QChar ch : isbn10) {
        if (ch != QLatin1Char('-') && !ch.isSpace()) {
            clean.append(ch);
        }
    }
    if (!is_valid_isbn10(clean)) {
        return {};
    }
    const QString prefix = QStringLiteral("978") + clean.left(9);
    int sum = 0;
    for (int i = 0; i < prefix.size(); ++i) {
        const int d = prefix.at(i).digitValue();
        const int weight = (i % 2 == 0) ? 1 : 3;
        sum += weight * d;
    }
    const int check = (10 - (sum % 10)) % 10;
    return prefix + QString::number(check);
}

QString normalize_isbn(const QString& raw) {
    QString trimmed = raw.trimmed();
    const QString lower = trimmed.toLower();
    constexpr const char* kPrefixes[] = {
        "e-isbn-13:", "e-isbn-10:", "e-isbn:",  "eisbn:",
        "isbn-13:",   "isbn-10:",   "isbn13:",  "isbn10:",  "isbn:",
        "e-isbn-13",  "e-isbn-10",  "e-isbn",   "eisbn",
        "isbn-13",    "isbn-10",    "isbn13",   "isbn10",   "isbn",
    };
    for (const char* prefix : kPrefixes) {
        const QString p = QString::fromLatin1(prefix);
        if (lower.startsWith(p)) {
            trimmed = trimmed.mid(p.size());
            break;
        }
    }

    QString clean;
    clean.reserve(trimmed.size());
    for (const QChar ch : trimmed) {
        if (ch != QLatin1Char('-') && ch != QLatin1Char(':') && !ch.isSpace()) {
            clean.append(ch);
        }
    }

    if (clean.size() == 13 && is_valid_isbn13(clean)) {
        return clean;
    }
    if (clean.size() == 10 && is_valid_isbn10(clean)) {
        return isbn10_to_isbn13(clean);
    }
    return {};
}

bool is_valid_isbn(const QString& normalized_isbn) {
    return is_valid_isbn13(normalized_isbn);
}

namespace {

[[nodiscard]] CrossRefWork parse_crossref_message_object(const QJsonObject& msg) {

    CrossRefWork work;
    work.source_name = QStringLiteral("CrossRef");
    work.doi = normalize_doi(msg.value(QStringLiteral("DOI")).toString());
    work.title = first_json_string(msg, "title");
    work.venue = first_json_string(msg, "container-title");
    work.venue_short = first_json_string(msg, "short-container-title");
    work.publisher = first_json_string(msg, "publisher");
    work.volume = first_json_string(msg, "volume");
    work.pages = first_json_string(msg, "page");
    work.document_type = map_document_type(msg.value(QStringLiteral("type")).toString());
    work.abstract_text = strip_html_entities(msg.value(QStringLiteral("abstract")).toString());
    extract_date_parts(msg, work.year, work.publication_date);

    const QJsonArray auth_arr = msg.value(QStringLiteral("author")).toArray();
    for (const QJsonValue& aval : auth_arr) {
        if (!aval.isObject()) {
            continue;
        }
        const QJsonObject aobj = aval.toObject();
        AuthorName a;
        a.first_name = aobj.value(QStringLiteral("given")).toString().simplified();
        a.last_name = aobj.value(QStringLiteral("family")).toString().simplified();
        if (a.first_name.isEmpty() && a.last_name.isEmpty()) {
            a.last_name = aobj.value(QStringLiteral("name")).toString().simplified();
        }
        if (!a.first_name.isEmpty() || !a.last_name.isEmpty()) {
            work.authors.push_back(std::move(a));
        }
    }

    static const QRegularExpression year_re(QStringLiteral(R"(\b(1[89]\d{2}|20[0-2]\d)\b)"));
    const QJsonArray ref_arr = msg.value(QStringLiteral("reference")).toArray();
    int ref_idx = 0;
    for (const QJsonValue& rval : ref_arr) {
        if (!rval.isObject()) {
            continue;
        }
        const QJsonObject robj = rval.toObject();
        PaperReference ref;
        ref.id = QStringLiteral("cr:%1").arg(ref_idx++);
        ref.doi = normalize_doi(robj.value(QStringLiteral("DOI")).toString());
        ref.title = robj.value(QStringLiteral("article-title")).toString().simplified();
        if (ref.title.isEmpty()) {
            ref.title = robj.value(QStringLiteral("volume-title")).toString().simplified();
        }
        ref.authors_display = robj.value(QStringLiteral("author")).toString().simplified();
        ref.venue = robj.value(QStringLiteral("journal-title")).toString().simplified();
        ref.raw_citation =
            strip_html_entities(robj.value(QStringLiteral("unstructured")).toString());

        const QString raw_year = robj.value(QStringLiteral("year")).toString().simplified();
        QRegularExpressionMatch m = year_re.match(raw_year);
        if (!m.hasMatch() && !ref.raw_citation.isEmpty()) {
            m = year_re.match(ref.raw_citation);
        }
        if (m.hasMatch()) {
            bool ok = false;
            const int y = m.captured(1).toInt(&ok);
            if (ok) {
                ref.year = y;
            }
        }

        if (ref.raw_citation.isEmpty()) {
            QStringList parts;
            if (!ref.authors_display.isEmpty()) {
                parts.append(ref.authors_display);
            }
            if (ref.year.has_value()) {
                parts.append(QStringLiteral("(%1)").arg(*ref.year));
            }
            if (!ref.title.isEmpty()) {
                parts.append(ref.title);
            }
            if (!ref.venue.isEmpty()) {
                parts.append(ref.venue);
            }
            if (!ref.doi.isEmpty()) {
                parts.append(QStringLiteral("doi:") + ref.doi);
            }
            ref.raw_citation = parts.join(QStringLiteral(". "));
        }
        work.references.push_back(std::move(ref));
    }

    return work;
}

[[nodiscard]] int book_work_rank(const QString& work_type) {
    if (work_type == QStringLiteral("book") || work_type == QStringLiteral("monograph") ||
        work_type == QStringLiteral("edited-book") ||
        work_type == QStringLiteral("reference-book")) {
        return 2;
    }
    if (work_type == QStringLiteral("book-series") || work_type == QStringLiteral("book-set")) {
        return 1;
    }
    return 0;
}

[[nodiscard]] bool is_generic_book_part_title(const QString& title) {
    const QString lower = title.trimmed().toLower();
    return lower == QStringLiteral("references") || lower == QStringLiteral("bibliography") ||
           lower == QStringLiteral("index") || lower == QStringLiteral("author index") ||
           lower == QStringLiteral("subject index") || lower == QStringLiteral("preface") ||
           lower == QStringLiteral("foreword") || lower == QStringLiteral("introduction") ||
           lower == QStringLiteral("contents") || lower == QStringLiteral("table of contents") ||
           lower == QStringLiteral("title page") || lower == QStringLiteral("frontmatter") ||
           lower == QStringLiteral("backmatter") || lower == QStringLiteral("copyright");
}

[[nodiscard]] std::optional<int> parse_year_from_date_str(const QString& s) {
    static const QRegularExpression year_re(QStringLiteral(R"(\b(1[89]\d{2}|20\d{2})\b)"));
    const QRegularExpressionMatch m = year_re.match(s);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    bool ok = false;
    const int y = m.captured(1).toInt(&ok);
    return ok ? std::optional<int>(y) : std::nullopt;
}

}  // namespace

std::expected<CrossRefWork, QString> parse_crossref_work_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid CrossRef JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    const QJsonValue msg_val = root.value(QStringLiteral("message"));
    if (!msg_val.isObject()) {
        return std::unexpected(QStringLiteral("CrossRef response is missing 'message' object."));
    }
    return parse_crossref_message_object(msg_val.toObject());
}

std::expected<CrossRefWork, QString> parse_crossref_isbn_search_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid CrossRef JSON: %1").arg(err.errorString()));
    }

    const QJsonArray items =
        doc.object().value(QStringLiteral("message")).toObject().value(QStringLiteral("items")).toArray();
    bool found_best = false;
    int best_rank = 0;
    for (const QJsonValue& val : items) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        const QString work_type = obj.value(QStringLiteral("type")).toString();
        const int rank = book_work_rank(work_type);
        const QString title = first_json_string(obj, "title");
        if (rank <= 0 || title.isEmpty() || is_generic_book_part_title(title)) {
            continue;
        }
        if (!found_best || rank > best_rank) {
            found_best = true;
            best_rank = rank;
        }
    }
    if (!found_best) {
        return std::unexpected(QStringLiteral("No book-level CrossRef match found for ISBN."));
    }

    // Re-read from items to avoid dangling pointer to temporary QJsonObject.
    for (const QJsonValue& val : items) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        const QString work_type = obj.value(QStringLiteral("type")).toString();
        const int rank = book_work_rank(work_type);
        const QString title = first_json_string(obj, "title");
        if (rank == best_rank && !title.isEmpty() && !is_generic_book_part_title(title)) {
            CrossRefWork work = parse_crossref_message_object(obj);
            work.source_name = QStringLiteral("CrossRef (ISBN)");
            const QJsonArray isbns = obj.value(QStringLiteral("ISBN")).toArray();
            if (!isbns.isEmpty()) {
                work.isbn = normalize_isbn(isbns.first().toString());
            }
            return work;
        }
    }
    return std::unexpected(QStringLiteral("No book-level CrossRef match found for ISBN."));
}

std::expected<CrossRefWork, QString> parse_open_library_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid Open Library JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    QJsonObject entry;
    QString found_isbn;
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (it.key().startsWith(QStringLiteral("ISBN:")) && it.value().isObject()) {
            found_isbn = normalize_isbn(it.key().mid(5));
            entry = it.value().toObject();
            break;
        }
    }
    if (entry.isEmpty()) {
        return std::unexpected(QStringLiteral("Open Library returned no entry for this ISBN."));
    }

    const QString raw_title = entry.value(QStringLiteral("title")).toString().simplified();
    if (raw_title.isEmpty()) {
        return std::unexpected(QStringLiteral("Open Library entry is missing title."));
    }
    const QString subtitle = entry.value(QStringLiteral("subtitle")).toString().simplified();

    CrossRefWork work;
    work.source_name = QStringLiteral("Open Library");
    work.document_type = QStringLiteral("book");
    work.isbn = found_isbn;
    work.title = subtitle.isEmpty() ? raw_title : (raw_title + QStringLiteral(": ") + subtitle);

    const QJsonArray authors_arr = entry.value(QStringLiteral("authors")).toArray();
    for (const QJsonValue& aval : authors_arr) {
        if (!aval.isObject()) {
            continue;
        }
        const QString name = aval.toObject().value(QStringLiteral("name")).toString().simplified();
        if (!name.isEmpty()) {
            work.authors.push_back(split_author_name(name));
        }
    }

    work.publication_date = entry.value(QStringLiteral("publish_date")).toString().simplified();
    work.year = parse_year_from_date_str(work.publication_date);

    const QJsonArray pubs_arr = entry.value(QStringLiteral("publishers")).toArray();
    if (!pubs_arr.isEmpty() && pubs_arr.first().isObject()) {
        work.publisher = pubs_arr.first().toObject().value(QStringLiteral("name")).toString().simplified();
    }

    const QJsonArray subj_arr = entry.value(QStringLiteral("subjects")).toArray();
    for (const QJsonValue& sval : subj_arr) {
        if (!sval.isObject()) {
            continue;
        }
        const QString s = sval.toObject().value(QStringLiteral("name")).toString().simplified();
        if (!s.isEmpty()) {
            work.keywords.push_back(s);
            if (work.keywords.size() >= 10) {
                break;
            }
        }
    }

    QString notes = entry.value(QStringLiteral("notes")).toString().simplified();
    if (notes.isEmpty()) {
        const QJsonArray excerpts = entry.value(QStringLiteral("excerpts")).toArray();
        if (!excerpts.isEmpty() && excerpts.first().isObject()) {
            notes = excerpts.first().toObject().value(QStringLiteral("text")).toString().simplified();
        }
    }
    work.abstract_text = notes;
    return work;
}

std::expected<CrossRefWork, QString> parse_google_books_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid Google Books JSON: %1").arg(err.errorString()));
    }

    const QJsonArray items = doc.object().value(QStringLiteral("items")).toArray();
    if (items.isEmpty() || !items.first().isObject()) {
        return std::unexpected(QStringLiteral("Google Books returned no items for this ISBN."));
    }
    const QJsonObject info = items.first().toObject().value(QStringLiteral("volumeInfo")).toObject();
    const QString raw_title = info.value(QStringLiteral("title")).toString().simplified();
    if (raw_title.isEmpty()) {
        return std::unexpected(QStringLiteral("Google Books entry is missing title."));
    }
    const QString subtitle = info.value(QStringLiteral("subtitle")).toString().simplified();

    CrossRefWork work;
    work.source_name = QStringLiteral("Google Books");
    work.document_type = QStringLiteral("book");
    work.title = subtitle.isEmpty() ? raw_title : (raw_title + QStringLiteral(": ") + subtitle);

    const QJsonArray authors_arr = info.value(QStringLiteral("authors")).toArray();
    for (const QJsonValue& aval : authors_arr) {
        const QString name = aval.toString().simplified();
        if (!name.isEmpty()) {
            work.authors.push_back(split_author_name(name));
        }
    }

    work.publication_date = info.value(QStringLiteral("publishedDate")).toString().simplified();
    work.year = parse_year_from_date_str(work.publication_date);
    work.publisher = info.value(QStringLiteral("publisher")).toString().simplified();
    work.abstract_text = strip_html_entities(info.value(QStringLiteral("description")).toString());

    const QJsonArray cats = info.value(QStringLiteral("categories")).toArray();
    for (const QJsonValue& cval : cats) {
        const QString c = cval.toString().simplified();
        if (!c.isEmpty()) {
            work.keywords.push_back(c);
            if (work.keywords.size() >= 10) {
                break;
            }
        }
    }

    const QJsonArray id_arr = info.value(QStringLiteral("industryIdentifiers")).toArray();
    for (const QJsonValue& ival : id_arr) {
        if (!ival.isObject()) {
            continue;
        }
        const QJsonObject iobj = ival.toObject();
        const QString type = iobj.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("ISBN_13")) {
            work.isbn = normalize_isbn(iobj.value(QStringLiteral("identifier")).toString());
            break;
        }
        if (type == QStringLiteral("ISBN_10") && work.isbn.isEmpty()) {
            work.isbn = normalize_isbn(iobj.value(QStringLiteral("identifier")).toString());
        }
    }

    return work;
}

[[nodiscard]] QString reconstruct_openalex_abstract(const QJsonValue& inv_val) {
    if (!inv_val.isObject()) {
        return {};
    }
    const QJsonObject inv = inv_val.toObject();
    std::vector<std::pair<int, QString>> tokens;
    for (auto it = inv.constBegin(); it != inv.constEnd(); ++it) {
        if (!it.value().isArray()) {
            continue;
        }
        const QString word = it.key();
        for (const QJsonValue& pos_val : it.value().toArray()) {
            if (pos_val.isDouble()) {
                tokens.emplace_back(pos_val.toInt(), word);
            }
        }
    }
    if (tokens.empty()) {
        return {};
    }
    std::sort(tokens.begin(), tokens.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    QStringList words;
    words.reserve(static_cast<qsizetype>(tokens.size()));
    for (const auto& [_, word] : tokens) {
        words.append(word);
    }
    return strip_html_entities(words.join(QLatin1Char(' ')));
}

std::expected<CrossRefWork, QString> parse_openalex_work_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid OpenAlex JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error")) ||
        root.value(QStringLiteral("status")).toString().compare(
            QStringLiteral("error"), Qt::CaseInsensitive) == 0) {
        const QString msg = root.value(QStringLiteral("message")).toString().simplified();
        return std::unexpected(msg.isEmpty() ? QStringLiteral("OpenAlex returned an error.") : msg);
    }

    CrossRefWork work;
    work.source_name = QStringLiteral("OpenAlex");

    const QJsonObject ids_obj = root.value(QStringLiteral("ids")).toObject();
    work.doi = normalize_doi(root.value(QStringLiteral("doi")).toString());
    if (work.doi.isEmpty()) {
        work.doi = normalize_doi(ids_obj.value(QStringLiteral("doi")).toString());
    }
    const QString raw_arxiv = ids_obj.value(QStringLiteral("arxiv")).toString();
    if (!raw_arxiv.isEmpty()) {
        work.arxiv_id = normalize_arxiv_id(raw_arxiv);
    }

    work.title = root.value(QStringLiteral("title")).toString().simplified();
    if (work.title.isEmpty()) {
        work.title = root.value(QStringLiteral("display_name")).toString().simplified();
    }

    work.publication_date = root.value(QStringLiteral("publication_date")).toString().simplified();
    if (const auto y = json_int_part(root.value(QStringLiteral("publication_year")))) {
        work.year = *y;
    } else if (const auto y2 = parse_year_prefix(work.publication_date)) {
        work.year = *y2;
    }
    if (work.publication_date.isEmpty() && work.year.has_value()) {
        work.publication_date = QString::number(*work.year);
    }

    const QJsonArray authorships = root.value(QStringLiteral("authorships")).toArray();
    for (const QJsonValue& aval : authorships) {
        if (!aval.isObject()) {
            continue;
        }
        const QJsonObject aobj = aval.toObject();
        QString disp = aobj.value(QStringLiteral("author"))
                           .toObject()
                           .value(QStringLiteral("display_name"))
                           .toString()
                           .simplified();
        if (disp.isEmpty()) {
            disp = aobj.value(QStringLiteral("raw_author_name")).toString().simplified();
        }
        AuthorName author = split_author_name(disp);
        if (!author.first_name.isEmpty() || !author.last_name.isEmpty()) {
            work.authors.push_back(std::move(author));
        }
    }

    const QJsonObject source_obj = root.value(QStringLiteral("primary_location"))
                                       .toObject()
                                       .value(QStringLiteral("source"))
                                       .toObject();
    work.venue = source_obj.value(QStringLiteral("display_name")).toString().simplified();
    work.publisher =
        source_obj.value(QStringLiteral("host_organization_name")).toString().simplified();

    const QJsonObject biblio = root.value(QStringLiteral("biblio")).toObject();
    work.volume = json_scalar_string(biblio.value(QStringLiteral("volume")));
    work.pages = format_page_range(json_scalar_string(biblio.value(QStringLiteral("first_page"))),
                                   json_scalar_string(biblio.value(QStringLiteral("last_page"))));
    work.document_type = map_document_type(root.value(QStringLiteral("type")).toString());

    work.abstract_text =
        reconstruct_openalex_abstract(root.value(QStringLiteral("abstract_inverted_index")));

    if (work.title.isEmpty() && work.authors.empty()) {
        return std::unexpected(
            QStringLiteral("OpenAlex response is missing title and authors."));
    }

    return work;
}

std::expected<CrossRefWork, QString> parse_datacite_work_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid DataCite JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    const QJsonValue data_val = root.value(QStringLiteral("data"));
    if (!data_val.isObject()) {
        return std::unexpected(QStringLiteral("DataCite response is missing 'data' object."));
    }
    const QJsonObject data_obj = data_val.toObject();
    const QJsonValue attrs_val = data_obj.value(QStringLiteral("attributes"));
    if (!attrs_val.isObject()) {
        return std::unexpected(
            QStringLiteral("DataCite response is missing 'data.attributes' object."));
    }
    const QJsonObject attrs = attrs_val.toObject();

    CrossRefWork work;
    work.source_name = QStringLiteral("DataCite");
    work.doi = normalize_doi(attrs.value(QStringLiteral("doi")).toString());
    if (work.doi.isEmpty()) {
        work.doi = normalize_doi(data_obj.value(QStringLiteral("id")).toString());
    }

    const QJsonArray titles = attrs.value(QStringLiteral("titles")).toArray();
    for (const QJsonValue& tval : titles) {
        if (!tval.isObject()) {
            continue;
        }
        const QString t = tval.toObject().value(QStringLiteral("title")).toString().simplified();
        if (!t.isEmpty()) {
            work.title = t;
            break;
        }
    }

    const QJsonArray creators = attrs.value(QStringLiteral("creators")).toArray();
    for (const QJsonValue& cval : creators) {
        if (!cval.isObject()) {
            continue;
        }
        const QJsonObject cobj = cval.toObject();
        AuthorName author;
        author.first_name = cobj.value(QStringLiteral("givenName")).toString().simplified();
        author.last_name = cobj.value(QStringLiteral("familyName")).toString().simplified();
        if (author.first_name.isEmpty() && author.last_name.isEmpty()) {
            author = split_author_name(cobj.value(QStringLiteral("name")).toString());
        }
        if (!author.first_name.isEmpty() || !author.last_name.isEmpty()) {
            work.authors.push_back(std::move(author));
        }
    }

    const QJsonValue pub_val = attrs.value(QStringLiteral("publisher"));
    if (pub_val.isString()) {
        work.publisher = pub_val.toString().simplified();
    } else if (pub_val.isObject()) {
        work.publisher = pub_val.toObject().value(QStringLiteral("name")).toString().simplified();
    }

    if (const auto y = json_int_part(attrs.value(QStringLiteral("publicationYear")))) {
        work.year = *y;
        work.publication_date = QString::number(*y);
    }

    const QJsonObject container = attrs.value(QStringLiteral("container")).toObject();
    work.venue = container.value(QStringLiteral("title")).toString().simplified();
    work.volume = json_scalar_string(container.value(QStringLiteral("volume")));
    work.pages =
        format_page_range(json_scalar_string(container.value(QStringLiteral("firstPage"))),
                          json_scalar_string(container.value(QStringLiteral("lastPage"))));

    const QJsonArray descriptions = attrs.value(QStringLiteral("descriptions")).toArray();
    for (const QJsonValue& dval : descriptions) {
        if (!dval.isObject()) {
            continue;
        }
        const QJsonObject dobj = dval.toObject();
        if (dobj.value(QStringLiteral("descriptionType"))
                .toString()
                .compare(QStringLiteral("Abstract"), Qt::CaseInsensitive) == 0) {
            const QString desc =
                strip_html_entities(dobj.value(QStringLiteral("description")).toString());
            if (!desc.isEmpty()) {
                work.abstract_text = desc;
                break;
            }
        }
    }

    work.document_type = map_document_type(attrs.value(QStringLiteral("types"))
                                                 .toObject()
                                                 .value(QStringLiteral("resourceTypeGeneral"))
                                                 .toString());

    if (work.title.isEmpty() && work.authors.empty()) {
        return std::unexpected(
            QStringLiteral("DataCite response is missing title and creators."));
    }

    return work;
}

namespace {

std::vector<PaperReference> parse_semanticscholar_reference_list(const QJsonObject& root) {
    std::vector<PaperReference> refs;
    const QJsonArray ref_arr = root.value(QStringLiteral("references")).toArray();
    refs.reserve(static_cast<std::size_t>(ref_arr.size()));
    for (const QJsonValue& rval : ref_arr) {
        if (!rval.isObject()) {
            continue;
        }
        const QJsonObject robj = rval.toObject();
        PaperReference ref;
        ref.title = robj.value(QStringLiteral("title")).toString().simplified();
        ref.year = json_int_part(robj.value(QStringLiteral("year")));
        ref.venue = robj.value(QStringLiteral("venue")).toString().simplified();

        QStringList auth_names;
        const QJsonArray auth_arr = robj.value(QStringLiteral("authors")).toArray();
        for (const QJsonValue& aval : auth_arr) {
            if (!aval.isObject()) {
                continue;
            }
            const QString name = aval.toObject().value(QStringLiteral("name")).toString().simplified();
            if (!name.isEmpty()) {
                auth_names.append(name);
            }
        }
        ref.authors_display = auth_names.join(QStringLiteral(", "));

        const QJsonObject ext = robj.value(QStringLiteral("externalIds")).toObject();
        ref.doi = normalize_doi(ext.value(QStringLiteral("DOI")).toString());
        const QString raw_arxiv = ext.value(QStringLiteral("ArXiv")).toString();
        if (!raw_arxiv.isEmpty()) {
            ref.arxiv_id = normalize_arxiv_id(raw_arxiv);
        }

        if (ref.title.isEmpty() && ref.doi.isEmpty() && ref.arxiv_id.isEmpty()) {
            continue;
        }

        QStringList raw_parts;
        if (!ref.authors_display.isEmpty()) {
            raw_parts.append(ref.authors_display);
        }
        if (!ref.title.isEmpty()) {
            raw_parts.append(ref.title);
        }
        if (!ref.venue.isEmpty()) {
            raw_parts.append(ref.venue);
        }
        if (ref.year.has_value()) {
            raw_parts.append(QString::number(*ref.year));
        }
        ref.raw_citation = raw_parts.join(QStringLiteral(". "));
        refs.push_back(std::move(ref));
    }
    return refs;
}

}  // namespace

std::expected<CrossRefWork, QString> parse_semanticscholar_work_json(
    const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid Semantic Scholar JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error")) ||
        (root.contains(QStringLiteral("message")) && !root.contains(QStringLiteral("title")))) {
        const QString msg = root.value(QStringLiteral("error")).toString().isEmpty()
                                ? root.value(QStringLiteral("message")).toString().simplified()
                                : root.value(QStringLiteral("error")).toString().simplified();
        return std::unexpected(
            msg.isEmpty() ? QStringLiteral("Semantic Scholar returned an error.") : msg);
    }

    CrossRefWork work;
    work.source_name = QStringLiteral("Semantic Scholar");
    work.title = root.value(QStringLiteral("title")).toString().simplified();

    const QJsonArray auth_arr = root.value(QStringLiteral("authors")).toArray();
    for (const QJsonValue& aval : auth_arr) {
        if (!aval.isObject()) {
            continue;
        }
        AuthorName author =
            split_author_name(aval.toObject().value(QStringLiteral("name")).toString());
        if (!author.first_name.isEmpty() || !author.last_name.isEmpty()) {
            work.authors.push_back(std::move(author));
        }
    }

    if (const auto y = json_int_part(root.value(QStringLiteral("year")))) {
        work.year = *y;
        work.publication_date = QString::number(*y);
    }

    const QJsonObject journal = root.value(QStringLiteral("journal")).toObject();
    work.venue = root.value(QStringLiteral("venue")).toString().simplified();
    if (work.venue.isEmpty()) {
        work.venue = root.value(QStringLiteral("publicationVenue"))
                         .toObject()
                         .value(QStringLiteral("name"))
                         .toString()
                         .simplified();
    }
    if (work.venue.isEmpty()) {
        work.venue = journal.value(QStringLiteral("name")).toString().simplified();
    }

    work.volume = json_scalar_string(journal.value(QStringLiteral("volume")));
    work.pages = json_scalar_string(journal.value(QStringLiteral("pages")));

    const QJsonObject ext = root.value(QStringLiteral("externalIds")).toObject();
    work.doi = normalize_doi(ext.value(QStringLiteral("DOI")).toString());
    const QString raw_arxiv = ext.value(QStringLiteral("ArXiv")).toString();
    if (!raw_arxiv.isEmpty()) {
        work.arxiv_id = normalize_arxiv_id(raw_arxiv);
    }

    work.abstract_text = strip_html_entities(root.value(QStringLiteral("abstract")).toString());

    work.document_type = QStringLiteral("document");
    const QJsonArray pub_types = root.value(QStringLiteral("publicationTypes")).toArray();
    for (const QJsonValue& pt_val : pub_types) {
        const QString mapped = map_document_type(pt_val.toString());
        if (mapped != QStringLiteral("document")) {
            work.document_type = mapped;
            if (pt_val.toString().compare(QStringLiteral("Review"), Qt::CaseInsensitive) != 0) {
                break;
            }
        }
    }

    work.references = parse_semanticscholar_reference_list(root);

    if (work.title.isEmpty() && work.authors.empty()) {
        return std::unexpected(
            QStringLiteral("Semantic Scholar response is missing title and authors."));
    }

    return work;
}

std::expected<std::vector<PaperReference>, QString> parse_semanticscholar_references_json(
    const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid Semantic Scholar JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error")) ||
        (root.contains(QStringLiteral("message")) && !root.contains(QStringLiteral("references")))) {
        const QString msg = root.value(QStringLiteral("error")).toString().isEmpty()
                                ? root.value(QStringLiteral("message")).toString().simplified()
                                : root.value(QStringLiteral("error")).toString().simplified();
        return std::unexpected(
            msg.isEmpty() ? QStringLiteral("Semantic Scholar returned an error.") : msg);
    }

    return parse_semanticscholar_reference_list(root);
}

std::expected<CrossRefWork, QString> parse_csl_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid CSL-JSON: %1").arg(err.errorString()));
    }

    const QJsonObject root = doc.object();
    CrossRefWork work;
    work.source_name = QStringLiteral("doi.org (CSL-JSON)");
    work.doi = normalize_doi(root.value(QStringLiteral("DOI")).toString());
    work.title = first_json_string(root, "title");
    work.venue = first_json_string(root, "container-title");
    work.venue_short = first_json_string(root, "container-title-short");
    work.publisher = first_json_string(root, "publisher");
    work.volume = first_json_string(root, "volume");
    work.pages = first_json_string(root, "page");
    work.document_type = map_document_type(root.value(QStringLiteral("type")).toString());
    work.abstract_text = strip_html_entities(root.value(QStringLiteral("abstract")).toString());
    extract_date_parts(root, work.year, work.publication_date);

    const QJsonArray auth_arr = root.value(QStringLiteral("author")).toArray();
    for (const QJsonValue& aval : auth_arr) {
        if (!aval.isObject()) {
            continue;
        }
        const QJsonObject aobj = aval.toObject();
        AuthorName a;
        a.first_name = aobj.value(QStringLiteral("given")).toString().simplified();
        a.last_name = aobj.value(QStringLiteral("family")).toString().simplified();
        if (a.first_name.isEmpty() && a.last_name.isEmpty()) {
            QString literal = aobj.value(QStringLiteral("literal")).toString().simplified();
            if (literal.isEmpty()) {
                literal = aobj.value(QStringLiteral("name")).toString().simplified();
            }
            a = split_author_name(literal);
        }
        if (!a.first_name.isEmpty() || !a.last_name.isEmpty()) {
            work.authors.push_back(std::move(a));
        }
    }

    if (work.title.isEmpty() && work.authors.empty()) {
        return std::unexpected(QStringLiteral("CSL-JSON response is missing title and authors."));
    }

    return work;
}

std::expected<CrossRefWork, QString> parse_arxiv_atom_xml(const QByteArray& xml_bytes) {
    if (xml_bytes.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Empty arXiv XML response."));
    }

    QXmlStreamReader xml(xml_bytes);
    CrossRefWork work;
    work.source_name = QStringLiteral("arXiv");
    work.publisher = QStringLiteral("arXiv");
    work.document_type = QStringLiteral("preprint");

    bool in_entry = false;
    bool found_entry = false;
    bool in_author = false;
    QString primary_category;

    while (!xml.atEnd()) {
        const QXmlStreamReader::TokenType token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QStringView name = xml.name();
            if (!in_entry) {
                if (name == u"entry") {
                    in_entry = true;
                    found_entry = true;
                }
                continue;
            }

            if (name == u"id") {
                work.arxiv_id = normalize_arxiv_id(
                    xml.readElementText(QXmlStreamReader::SkipChildElements));
            } else if (name == u"title") {
                work.title =
                    xml.readElementText(QXmlStreamReader::SkipChildElements).simplified();
            } else if (name == u"summary") {
                work.abstract_text =
                    xml.readElementText(QXmlStreamReader::SkipChildElements).simplified();
            } else if (name == u"published") {
                const QString pub =
                    xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
                if (pub.size() >= 10 && pub[4] == QLatin1Char('-') && pub[7] == QLatin1Char('-')) {
                    work.publication_date = pub.left(10);
                }
                if (const auto y = parse_year_prefix(pub)) {
                    work.year = *y;
                    if (work.publication_date.isEmpty()) {
                        work.publication_date = QString::number(*y);
                    }
                }
            } else if (name == u"author") {
                in_author = true;
            } else if (in_author && name == u"name") {
                AuthorName author = split_author_name(
                    xml.readElementText(QXmlStreamReader::SkipChildElements));
                if (!author.first_name.isEmpty() || !author.last_name.isEmpty()) {
                    work.authors.push_back(std::move(author));
                }
            } else if (name == u"primary_category") {
                primary_category =
                    xml.attributes().value(QStringLiteral("term")).toString().simplified();
            } else if (name == u"category") {
                const QString term =
                    xml.attributes().value(QStringLiteral("term")).toString().simplified();
                if (!term.isEmpty() &&
                    std::find(work.keywords.begin(), work.keywords.end(), term) ==
                        work.keywords.end()) {
                    work.keywords.push_back(term);
                }
            } else if (name == u"doi") {
                if (xml.namespaceUri().contains(u"arxiv") ||
                    xml.qualifiedName().startsWith(u"arxiv:")) {
                    work.doi = normalize_doi(
                        xml.readElementText(QXmlStreamReader::SkipChildElements));
                }
            } else if (name == u"journal_ref") {
                work.venue =
                    xml.readElementText(QXmlStreamReader::SkipChildElements).simplified();
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (xml.name() == u"author") {
                in_author = false;
            } else if (in_entry && xml.name() == u"entry") {
                in_entry = false;
                break;
            }
        }
    }

    if (xml.hasError()) {
        return std::unexpected(
            QStringLiteral("Invalid arXiv XML: %1").arg(xml.errorString()));
    }
    if (!found_entry) {
        return std::unexpected(QStringLiteral("arXiv response contained no <entry> element."));
    }
    if (work.title.compare(QStringLiteral("Error"), Qt::CaseInsensitive) == 0) {
        return std::unexpected(work.abstract_text.isEmpty()
                                   ? QStringLiteral("arXiv API returned an error entry.")
                                   : work.abstract_text);
    }
    if (work.arxiv_id.isEmpty() || work.title.isEmpty()) {
        return std::unexpected(QStringLiteral("arXiv entry is missing required id or title."));
    }

    if (work.venue.isEmpty()) {
        work.venue = primary_category.isEmpty()
                         ? QStringLiteral("arXiv")
                         : QStringLiteral("arXiv [%1]").arg(primary_category);
    }

    return work;
}

std::vector<ResolvedRefMetadata> parse_openalex_works_batch_json(const QByteArray& json_bytes) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return {};
    }

    const QJsonArray results = doc.object().value(QStringLiteral("results")).toArray();
    std::vector<ResolvedRefMetadata> out;
    out.reserve(static_cast<std::size_t>(results.size()));

    for (const QJsonValue& val : results) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        ResolvedRefMetadata item;
        item.doi = normalize_doi(obj.value(QStringLiteral("doi")).toString());
        if (item.doi.isEmpty()) {
            item.doi = normalize_doi(
                obj.value(QStringLiteral("ids")).toObject().value(QStringLiteral("doi")).toString());
        }
        item.title = obj.value(QStringLiteral("title")).toString().simplified();
        if (item.title.isEmpty()) {
            item.title = obj.value(QStringLiteral("display_name")).toString().simplified();
        }

        QStringList author_names;
        bool has_more_authors = false;
        const QJsonArray authorships = obj.value(QStringLiteral("authorships")).toArray();
        for (const QJsonValue& aval : authorships) {
            if (!aval.isObject()) {
                continue;
            }
            const QString disp = aval.toObject()
                                     .value(QStringLiteral("author"))
                                     .toObject()
                                     .value(QStringLiteral("display_name"))
                                     .toString()
                                     .simplified();
            if (disp.isEmpty()) {
                continue;
            }
            if (author_names.size() < 3) {
                author_names.append(disp);
            } else {
                has_more_authors = true;
                break;
            }
        }
        if (!author_names.isEmpty()) {
            item.authors_display = author_names.join(QStringLiteral(", "));
            if (has_more_authors) {
                item.authors_display.append(QStringLiteral(" et al."));
            }
        }

        if (const auto y = json_int_part(obj.value(QStringLiteral("publication_year")))) {
            item.year = *y;
        }
        item.venue = obj.value(QStringLiteral("primary_location"))
                         .toObject()
                         .value(QStringLiteral("source"))
                         .toObject()
                         .value(QStringLiteral("display_name"))
                         .toString()
                         .simplified();
        item.abstract_text =
            reconstruct_openalex_abstract(obj.value(QStringLiteral("abstract_inverted_index")));

        if (!item.doi.isEmpty() || !item.title.isEmpty()) {
            out.push_back(std::move(item));
        }
    }

    return out;
}

}  // namespace mouse
