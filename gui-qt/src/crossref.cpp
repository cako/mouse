#include "crossref.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

namespace mouse {

namespace {

[[nodiscard]] QString first_json_string(const QJsonObject& obj, const char* key) {
    const QJsonValue val = obj.value(QLatin1StringView(key));
    if (val.isString()) {
        return val.toString().simplified();
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        if (!arr.isEmpty() && arr.first().isString()) {
            return arr.first().toString().simplified();
        }
    }
    return {};
}

[[nodiscard]] QString map_crossref_type(const QString& raw_type) {
    const QString t = raw_type.trimmed().toLower();
    if (t == QStringLiteral("journal-article")) {
        return QStringLiteral("journal_article");
    }
    if (t == QStringLiteral("proceedings-article")) {
        return QStringLiteral("conference_proceedings");
    }
    if (t == QStringLiteral("book-chapter")) {
        return QStringLiteral("book_chapter");
    }
    if (t == QStringLiteral("book") || t == QStringLiteral("monograph") ||
        t == QStringLiteral("edited-book")) {
        return QStringLiteral("book");
    }
    if (t == QStringLiteral("dissertation")) {
        return QStringLiteral("thesis");
    }
    if (t == QStringLiteral("report")) {
        return QStringLiteral("report");
    }
    if (t == QStringLiteral("posted-content")) {
        return QStringLiteral("preprint");
    }
    return QStringLiteral("document");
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
        if (parts.isEmpty() || !parts[0].isDouble()) {
            continue;
        }
        const int y = parts[0].toInt();
        if (y <= 0) {
            continue;
        }
        out_year = y;
        if (parts.size() >= 3 && parts[1].isDouble() && parts[2].isDouble()) {
            out_pub_date = QStringLiteral("%1-%2-%3")
                               .arg(y, 4, 10, QLatin1Char('0'))
                               .arg(parts[1].toInt(), 2, 10, QLatin1Char('0'))
                               .arg(parts[2].toInt(), 2, 10, QLatin1Char('0'));
        } else if (parts.size() >= 2 && parts[1].isDouble()) {
            out_pub_date = QStringLiteral("%1-%2")
                               .arg(y, 4, 10, QLatin1Char('0'))
                               .arg(parts[1].toInt(), 2, 10, QLatin1Char('0'));
        } else {
            out_pub_date = QString::number(y);
        }
        return;
    }
}

[[nodiscard]] QString strip_jats_xml(QString raw) {
    if (raw.isEmpty()) {
        return {};
    }
    static const QRegularExpression tag_re(QStringLiteral("<[^>]+>"));
    raw.remove(tag_re);
    raw.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    raw.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    raw.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    raw.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    return raw.simplified();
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
    const QJsonObject msg = msg_val.toObject();

    CrossRefWork work;
    work.doi = normalize_doi(msg.value(QStringLiteral("DOI")).toString());
    work.title = first_json_string(msg, "title");
    work.venue = first_json_string(msg, "container-title");
    work.venue_short = first_json_string(msg, "short-container-title");
    work.publisher = first_json_string(msg, "publisher");
    work.volume = first_json_string(msg, "volume");
    work.pages = first_json_string(msg, "page");
    work.document_type = map_crossref_type(msg.value(QStringLiteral("type")).toString());
    work.abstract_text = strip_jats_xml(msg.value(QStringLiteral("abstract")).toString());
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

    static const QRegularExpression year_re(QStringLiteral(R"(\b(1[89]\d{2}|20\d{2})\b)"));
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
        ref.raw_citation = robj.value(QStringLiteral("unstructured")).toString().simplified();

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

}  // namespace mouse
