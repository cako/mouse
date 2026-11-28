#include "citation.hpp"

#include <QChar>
#include <QStringList>
#include <array>
#include <string_view>

namespace mouse {

namespace {

[[nodiscard]] QString ascii_alnum_lower(const QString& input) {
    const QString norm = input.normalized(QString::NormalizationForm_KD);
    QString out;
    out.reserve(norm.size());
    for (QChar ch : norm) {
        const ushort uc = ch.unicode();
        if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || (uc >= '0' && uc <= '9')) {
            out.append(ch.toLower());
        }
    }
    return out;
}

[[nodiscard]] bool is_title_stopword(const QString& word) {
    constexpr std::array<std::string_view, 16> kStops{{
        "the", "and", "for", "with", "from", "using", "via", "into",
        "that", "this", "are", "was", "were", "can", "not", "new",
    }};
    const QByteArray utf8 = word.toUtf8();
    const std::string_view sv(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    for (std::string_view s : kStops) {
        if (sv == s) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] QString first_significant_title_word(const QString& title) {
    QString cur;
    for (QChar ch : title) {
        if (ch.isLetterOrNumber()) {
            cur.append(ch);
        } else {
            const QString clean = ascii_alnum_lower(cur);
            if (clean.size() >= 3 && !is_title_stopword(clean)) {
                return clean;
            }
            cur.clear();
        }
    }
    const QString clean = ascii_alnum_lower(cur);
    if (clean.size() >= 3 && !is_title_stopword(clean)) {
        return clean;
    }
    return {};
}

[[nodiscard]] QString escape_bibtex_value(const QString& value) {
    QString out;
    out.reserve(value.size() + 8);
    for (QChar ch : value) {
        if (ch == QLatin1Char('&') || ch == QLatin1Char('%') || ch == QLatin1Char('_') ||
            ch == QLatin1Char('#') || ch == QLatin1Char('$')) {
            out.append(QLatin1Char('\\'));
        }
        out.append(ch);
    }
    return out;
}

[[nodiscard]] QString map_bibtex_entry_type(const QString& raw_type) {
    const QString t = raw_type.trimmed().toLower();
    if (t == QStringLiteral("journal_article") || t == QStringLiteral("journal-article")) {
        return QStringLiteral("article");
    }
    if (t == QStringLiteral("conference_proceedings") ||
        t == QStringLiteral("proceedings-article") ||
        t == QStringLiteral("conference-paper")) {
        return QStringLiteral("inproceedings");
    }
    if (t == QStringLiteral("book")) {
        return QStringLiteral("book");
    }
    if (t == QStringLiteral("book_chapter") || t == QStringLiteral("book-chapter")) {
        return QStringLiteral("incollection");
    }
    if (t == QStringLiteral("thesis") || t == QStringLiteral("dissertation")) {
        return QStringLiteral("phdthesis");
    }
    if (t == QStringLiteral("report") || t == QStringLiteral("techreport")) {
        return QStringLiteral("techreport");
    }
    return QStringLiteral("misc");
}

[[nodiscard]] QString format_initials(const QString& first_name, bool spaced) {
    const QString trimmed = first_name.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QStringList parts;
    const QStringList words = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString& w : words) {
        if (!w.isEmpty()) {
            parts.append(w.left(1).toUpper() + QLatin1Char('.'));
        }
    }
    return parts.join(spaced ? QStringLiteral(" ") : QStringLiteral(" "));
}

[[nodiscard]] QString format_apa_author(const AuthorName& a) {
    const QString last = a.last_name.trimmed();
    const QString initials = format_initials(a.first_name, true);
    if (!last.isEmpty() && !initials.isEmpty()) {
        return last + QStringLiteral(", ") + initials;
    }
    return !last.isEmpty() ? last : a.first_name.trimmed();
}

[[nodiscard]] QString format_ieee_author(const AuthorName& a) {
    const QString last = a.last_name.trimmed();
    const QString initials = format_initials(a.first_name, true);
    if (!initials.isEmpty() && !last.isEmpty()) {
        return initials + QLatin1Char(' ') + last;
    }
    return !last.isEmpty() ? last : a.first_name.trimmed();
}

[[nodiscard]] QString format_bibtex(const PaperDetails& details) {
    const QString entry_type = map_bibtex_entry_type(details.document_type);
    const QString key = make_bibtex_key(details);

    QStringList fields;
    auto add_field = [&fields](const QString& name, const QString& raw_val, bool brace = true) {
        const QString val = raw_val.trimmed();
        if (val.isEmpty()) {
            return;
        }
        const QString esc = brace ? escape_bibtex_value(val) : val;
        if (brace) {
            fields.append(QStringLiteral("  %1 = {%2}").arg(name, esc));
        } else {
            fields.append(QStringLiteral("  %1 = %2").arg(name, esc));
        }
    };

    if (!details.authors.empty()) {
        QStringList bib_authors;
        for (const AuthorName& a : details.authors) {
            const QString f = a.first_name.trimmed();
            const QString l = a.last_name.trimmed();
            if (!l.isEmpty() && !f.isEmpty()) {
                bib_authors.append(l + QStringLiteral(", ") + f);
            } else if (!l.isEmpty()) {
                bib_authors.append(l);
            } else if (!f.isEmpty()) {
                bib_authors.append(f);
            }
        }
        if (details.has_et_al) {
            bib_authors.append(QStringLiteral("others"));
        }
        add_field(QStringLiteral("author"), bib_authors.join(QStringLiteral(" and ")));
    } else if (!details.full_authors.trimmed().isEmpty()) {
        add_field(QStringLiteral("author"), details.full_authors);
    }

    add_field(QStringLiteral("title"), details.title.isEmpty() ? QStringLiteral("(Untitled)") : details.title);

    const QString primary_venue =
        !details.journal.trimmed().isEmpty() ? details.journal.trimmed() : details.venue.trimmed();
    if (entry_type == QStringLiteral("article")) {
        add_field(QStringLiteral("journal"), primary_venue);
    } else if (entry_type == QStringLiteral("inproceedings") ||
               entry_type == QStringLiteral("incollection")) {
        add_field(QStringLiteral("booktitle"),
                  !details.venue.trimmed().isEmpty() ? details.venue.trimmed() : primary_venue);
    } else if (!primary_venue.isEmpty()) {
        add_field(QStringLiteral("howpublished"), primary_venue);
    }

    if (details.year.has_value()) {
        add_field(QStringLiteral("year"), QString::number(*details.year), false);
    }
    add_field(QStringLiteral("volume"), details.volume);
    add_field(QStringLiteral("pages"), details.pages);
    add_field(QStringLiteral("publisher"), details.publisher);
    add_field(QStringLiteral("doi"), details.doi, true);
    if (!details.arxiv_id.trimmed().isEmpty()) {
        add_field(QStringLiteral("eprint"), details.arxiv_id.trimmed(), true);
        add_field(QStringLiteral("archivePrefix"), QStringLiteral("arXiv"), true);
    }

    return QStringLiteral("@%1{%2,\n%3\n}").arg(entry_type, key, fields.join(QStringLiteral(",\n")));
}

[[nodiscard]] QString format_apa(const PaperDetails& details) {
    QStringList parts;

    if (!details.authors.empty()) {
        QStringList apa_authors;
        for (const AuthorName& a : details.authors) {
            const QString formatted = format_apa_author(a);
            if (!formatted.isEmpty()) {
                apa_authors.append(formatted);
            }
        }
        if (!apa_authors.isEmpty()) {
            QString author_str;
            if (details.has_et_al) {
                author_str = apa_authors.join(QStringLiteral(", ")) + QStringLiteral(", et al.");
            } else if (apa_authors.size() == 1) {
                author_str = apa_authors.front();
            } else if (apa_authors.size() == 2) {
                author_str = apa_authors[0] + QStringLiteral(", & ") + apa_authors[1];
            } else {
                const QString last = apa_authors.takeLast();
                author_str = apa_authors.join(QStringLiteral(", ")) + QStringLiteral(", & ") + last;
            }
            parts.append(author_str);
        }
    } else if (!details.full_authors.trimmed().isEmpty()) {
        parts.append(details.full_authors.trimmed());
    }

    if (details.year.has_value()) {
        parts.append(QStringLiteral("(%1).").arg(*details.year));
    } else {
        parts.append(QStringLiteral("(n.d.)."));
    }

    const QString title = details.title.trimmed().isEmpty() ? QStringLiteral("(Untitled)")
                                                          : details.title.trimmed();
    parts.append(title.endsWith(QLatin1Char('.')) ? title : (title + QLatin1Char('.')));

    const QString venue =
        !details.journal.trimmed().isEmpty() ? details.journal.trimmed() : details.venue.trimmed();
    if (!venue.isEmpty()) {
        QString v = venue;
        if (!details.volume.trimmed().isEmpty()) {
            v.append(QStringLiteral(", %1").arg(details.volume.trimmed()));
        }
        if (!details.pages.trimmed().isEmpty()) {
            v.append(QStringLiteral(", %1").arg(details.pages.trimmed()));
        }
        parts.append(v.endsWith(QLatin1Char('.')) ? v : (v + QLatin1Char('.')));
    }

    const QString doi = details.doi.trimmed();
    const QString arxiv = details.arxiv_id.trimmed();
    if (!doi.isEmpty()) {
        const QString doi_url = doi.startsWith(QStringLiteral("http"), Qt::CaseInsensitive)
                                    ? doi
                                    : (QStringLiteral("https://doi.org/") + doi);
        parts.append(doi_url);
    } else if (!arxiv.isEmpty()) {
        parts.append(QStringLiteral("arXiv:%1").arg(arxiv));
    }

    return parts.join(QLatin1Char(' '));
}

[[nodiscard]] QString format_ieee(const PaperDetails& details) {
    QStringList clauses;

    if (!details.authors.empty()) {
        QStringList ieee_authors;
        for (const AuthorName& a : details.authors) {
            const QString formatted = format_ieee_author(a);
            if (!formatted.isEmpty()) {
                ieee_authors.append(formatted);
            }
        }
        if (!ieee_authors.isEmpty()) {
            QString author_str;
            if (details.has_et_al) {
                author_str = ieee_authors.join(QStringLiteral(", ")) + QStringLiteral(" et al.");
            } else if (ieee_authors.size() == 1) {
                author_str = ieee_authors.front();
            } else if (ieee_authors.size() == 2) {
                author_str = ieee_authors[0] + QStringLiteral(" and ") + ieee_authors[1];
            } else {
                const QString last = ieee_authors.takeLast();
                author_str = ieee_authors.join(QStringLiteral(", ")) + QStringLiteral(", and ") + last;
            }
            clauses.append(author_str);
        }
    } else if (!details.full_authors.trimmed().isEmpty()) {
        clauses.append(details.full_authors.trimmed());
    }

    const QString title = details.title.trimmed().isEmpty() ? QStringLiteral("(Untitled)")
                                                          : details.title.trimmed();
    clauses.append(QStringLiteral("\"%1,\"").arg(title));

    const QString venue =
        !details.journal.trimmed().isEmpty() ? details.journal.trimmed() : details.venue.trimmed();
    if (!venue.isEmpty()) {
        clauses.append(venue);
    }
    if (!details.volume.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("vol. %1").arg(details.volume.trimmed()));
    }
    if (!details.pages.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("pp. %1").arg(details.pages.trimmed()));
    }
    if (details.year.has_value()) {
        clauses.append(QString::number(*details.year));
    }

    const QString doi = details.doi.trimmed();
    const QString arxiv = details.arxiv_id.trimmed();
    if (!doi.isEmpty()) {
        clauses.append(QStringLiteral("doi: %1").arg(doi));
    } else if (!arxiv.isEmpty()) {
        clauses.append(QStringLiteral("arXiv:%1").arg(arxiv));
    }

    QString joined = clauses.join(QStringLiteral(", "));
    if (!joined.isEmpty() && !joined.endsWith(QLatin1Char('.'))) {
        joined.append(QLatin1Char('.'));
    }
    return joined;
}

}  // namespace

QString make_bibtex_key(const PaperDetails& details) {
    QString author_part;
    if (!details.authors.empty()) {
        const QString last = details.authors.front().last_name.trimmed();
        const QString first = details.authors.front().first_name.trimmed();
        author_part = ascii_alnum_lower(last.isEmpty() ? first : last);
    } else if (!details.full_authors.trimmed().isEmpty()) {
        const QString first_chunk = details.full_authors.section(QLatin1Char(','), 0, 0).trimmed();
        const QStringList words = first_chunk.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!words.isEmpty()) {
            author_part = ascii_alnum_lower(words.back());
        }
    }

    const QString year_part = details.year.has_value() ? QString::number(*details.year) : QString();
    const QString title_part = first_significant_title_word(details.title);

    const QString combined = author_part + year_part + title_part;
    if (!combined.isEmpty()) {
        return combined;
    }
    return QStringLiteral("paper") + details.id.left(8);
}

QString format_citation(const PaperDetails& details, CitationFormat format) {
    switch (format) {
        case CitationFormat::BibTeX:
            return format_bibtex(details);
        case CitationFormat::Apa:
            return format_apa(details);
        case CitationFormat::Ieee:
            return format_ieee(details);
    }
    return format_bibtex(details);
}

}  // namespace mouse
