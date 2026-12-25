#include "search_completer_popup.hpp"

#include <QFontMetrics>
#include <QKeyEvent>
#include <QListWidget>
#include <QPoint>
#include <QVBoxLayout>
#include <algorithm>
#include <array>

namespace mouse {

namespace {

[[nodiscard]] QString format_insert_value(const QString& value) {
    const QString trimmed = value.trimmed();
    const std::string utf8 = trimmed.toUtf8().toStdString();
    const bool needs_quotes =
        trimmed.isEmpty() ||
        std::any_of(utf8.begin(), utf8.end(), [](unsigned char c) {
            return c <= ' ' || c == '"' || c == '(' || c == ')' || c == '&' || c == '|';
        });
    if (!needs_quotes) {
        return trimmed + QLatin1Char(' ');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\" ").arg(escaped);
}

[[nodiscard]] bool any_word_starts_with(const QString& value, const QString& prefix) {
    if (prefix.isEmpty()) {
        return true;
    }
    const QStringView view(value);
    for (qsizetype i = 0; i < view.size(); ++i) {
        const bool at_word_start =
            (i == 0) || !view[i - 1].isLetterOrNumber();
        if (at_word_start && view.mid(i).startsWith(prefix, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::vector<SearchCompleterPopup::Suggestion> filter_facet_suggestions(
    const std::vector<FacetValue>& values,
    const QString& prefix_q,
    std::size_t max_items = 12) {
    std::vector<SearchCompleterPopup::Suggestion> tier1_prefix;
    std::vector<SearchCompleterPopup::Suggestion> tier2_word_prefix;
    std::vector<SearchCompleterPopup::Suggestion> tier3_substr;

    for (const FacetValue& fv : values) {
        const bool is_prefix =
            prefix_q.isEmpty() || fv.value.startsWith(prefix_q, Qt::CaseInsensitive);
        const bool is_word_prefix = !is_prefix && any_word_starts_with(fv.value, prefix_q);
        const bool is_substr =
            !is_prefix && !is_word_prefix && fv.value.contains(prefix_q, Qt::CaseInsensitive);
        if (!is_prefix && !is_word_prefix && !is_substr) {
            continue;
        }
        SearchCompleterPopup::Suggestion s;
        s.label = fv.value;
        s.detail = QStringLiteral("(%1)").arg(fv.count);
        s.insert_text = format_insert_value(fv.value);
        s.keep_open = false;
        if (is_prefix) {
            tier1_prefix.push_back(std::move(s));
            if (tier1_prefix.size() >= max_items) {
                break;
            }
        } else if (is_word_prefix) {
            tier2_word_prefix.push_back(std::move(s));
        } else {
            tier3_substr.push_back(std::move(s));
        }
    }

    for (auto& s : tier2_word_prefix) {
        if (tier1_prefix.size() >= max_items) {
            break;
        }
        tier1_prefix.push_back(std::move(s));
    }
    for (auto& s : tier3_substr) {
        if (tier1_prefix.size() >= max_items) {
            break;
        }
        tier1_prefix.push_back(std::move(s));
    }
    return tier1_prefix;
}

}  // namespace

SearchCompleterPopup::SearchCompleterPopup(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("searchCompleterPopup"));
    setFocusPolicy(Qt::NoFocus);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(0);

    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("searchCompleterList"));
    list_->setFocusPolicy(Qt::NoFocus);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setMouseTracking(true);
    layout->addWidget(list_);

    connect(list_, &QListWidget::itemPressed, this,
            [this](QListWidgetItem* item) { activate_item(item); });
    hide();
}

void SearchCompleterPopup::show_suggestions(QWidget* anchor,
                                            const std::vector<Suggestion>& items,
                                            bool passive_mode) {
    items_ = items;
    passive_mode_ = passive_mode;
    list_->clear();
    if (items_.empty()) {
        hide();
        return;
    }

    for (std::size_t i = 0; i < items_.size(); ++i) {
        const Suggestion& s = items_[i];
        const QString display =
            s.detail.isEmpty() ? s.label : QStringLiteral("%1    %2").arg(s.label, s.detail);
        auto* item = new QListWidgetItem(display, list_);
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    // Never pre-select row 0 so Enter submits typed text as-is; Tab still accepts row 0.
    list_->setCurrentRow(-1);

    reposition(anchor);
    show();
    raise();
}

void SearchCompleterPopup::reposition(QWidget* anchor) {
    if (items_.empty()) {
        return;
    }
    const int visible_rows = std::min<int>(static_cast<int>(items_.size()), 9);
    const int row_h = std::max(24, list_->sizeHintForRow(0));
    const int desired_h = visible_rows * row_h + 12;

    if (anchor != nullptr && parentWidget() != nullptr) {
        const QPoint pos = anchor->mapTo(parentWidget(), QPoint(0, anchor->height() + 4));
        const int pw = parentWidget()->width();
        const int ph = parentWidget()->height();
        const int x = std::clamp(pos.x(), 4, std::max(4, pw - 284));
        const int max_w = std::max(280, pw - x - 8);
        const int w = std::clamp(anchor->width(), 280, std::min(560, max_w));
        const int avail_h = std::max(80, ph - pos.y() - 8);
        const int h = std::min(desired_h, avail_h);
        setGeometry(x, pos.y(), w, h);
    } else {
        const int w = anchor != nullptr ? std::clamp(anchor->width(), 280, 560) : 360;
        resize(w, desired_h);
        if (anchor != nullptr) {
            move(anchor->mapToGlobal(QPoint(0, anchor->height() + 4)));
        }
    }
}

void SearchCompleterPopup::hide_popup() {
    items_.clear();
    passive_mode_ = false;
    list_->clear();
    hide();
}

bool SearchCompleterPopup::handle_key_event(QKeyEvent* event) {
    if (!isVisible() || list_->count() == 0 || event == nullptr) {
        return false;
    }

    const int key = event->key();
    if (key == Qt::Key_Down) {
        const int cur = list_->currentRow();
        const int next = (cur < 0) ? 0 : ((cur + 1) % list_->count());
        list_->setCurrentRow(next);
        passive_mode_ = false;
        return true;
    }
    if (key == Qt::Key_Up) {
        const int cur = list_->currentRow();
        const int prev = (cur <= 0) ? (list_->count() - 1) : (cur - 1);
        list_->setCurrentRow(prev);
        passive_mode_ = false;
        return true;
    }
    if (key == Qt::Key_Escape) {
        hide_popup();
        return true;
    }
    if (key == Qt::Key_Tab) {
        const int row = list_->currentRow() >= 0 ? list_->currentRow() : 0;
        activate_item(list_->item(row));
        return true;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        if (list_->currentRow() < 0) {
            hide_popup();
            return false;
        }
        activate_item(list_->currentItem());
        return true;
    }
    return false;
}

void SearchCompleterPopup::apply_font(const QFont& font) {
    setFont(font);
    list_->setFont(font);
}

int SearchCompleterPopup::suggestion_count() const {
    return list_->count();
}

int SearchCompleterPopup::current_row() const {
    return list_->currentRow();
}

void SearchCompleterPopup::activate_item(QListWidgetItem* item) {
    if (item == nullptr) {
        return;
    }
    const int idx = item->data(Qt::UserRole).toInt();
    if (idx < 0 || idx >= static_cast<int>(items_.size())) {
        return;
    }
    const Suggestion chosen = items_[static_cast<std::size_t>(idx)];
    hide_popup();
    emit suggestion_chosen(chosen);
}

std::vector<SearchCompleterPopup::Suggestion> build_search_suggestions(
    const CompletionContext& ctx,
    const SearchFacets& facets) {
    if (ctx.mode == CompletionContext::Mode::None) {
        return {};
    }

    const QString prefix_q =
        QString::fromUtf8(ctx.prefix.data(), static_cast<int>(ctx.prefix.size()));

    if (ctx.mode == CompletionContext::Mode::QualifierKey) {
        struct KeyEntry {
            const char* key;
            const char* detail;
        };
        static constexpr std::array<KeyEntry, 16> kQualifiers{{
            {"author:", "Filter by author name"},
            {"year:", "Publication year or range (2015..2024, >=2020)"},
            {"venue:", "Journal, conference, or short venue"},
            {"title:", "Search inside document titles"},
            {"abstract:", "Search inside abstracts"},
            {"text:", "Search inside full text"},
            {"keyword:", "Filter by document keyword"},
            {"tag:", "Filter by library tag"},
            {"has:", "Check presence (pdf, tex, abstract, doi, embeddings, refs)"},
            {"is:", "Enrichment state (unresolved, pending, enriched, needs-review)"},
            {"cites:", "Documents citing an author, title, or ID"},
            {"cited-by:", "Documents cited by an author, title, or ID"},
            {"doi:", "Match DOI"},
            {"arxiv:", "Match arXiv ID"},
            {"type:", "Document type (article, preprint, book, ...)"},
            {"publisher:", "Filter by publisher"},
        }};

        std::vector<SearchCompleterPopup::Suggestion> prefix_hits;
        std::vector<SearchCompleterPopup::Suggestion> substr_hits;
        for (const auto& entry : kQualifiers) {
            const QString key_q = QString::fromLatin1(entry.key);
            const bool is_prefix =
                prefix_q.isEmpty() || key_q.startsWith(prefix_q, Qt::CaseInsensitive);
            const bool is_substr =
                !is_prefix && key_q.contains(prefix_q, Qt::CaseInsensitive);
            if (!is_prefix && !is_substr) {
                continue;
            }
            SearchCompleterPopup::Suggestion s;
            s.label = key_q;
            s.detail = QString::fromLatin1(entry.detail);
            s.insert_text = key_q;
            s.keep_open = true;
            if (is_prefix) {
                prefix_hits.push_back(std::move(s));
            } else {
                substr_hits.push_back(std::move(s));
            }
        }
        prefix_hits.insert(prefix_hits.end(), std::make_move_iterator(substr_hits.begin()),
                           std::make_move_iterator(substr_hits.end()));
        return prefix_hits;
    }

    if (!ctx.qualifier.has_value()) {
        return {};
    }

    switch (*ctx.qualifier) {
        case QualifierKind::Author:
        case QualifierKind::Cites:
        case QualifierKind::CitedBy:
            return filter_facet_suggestions(facets.authors, prefix_q);
        case QualifierKind::Venue:
            return filter_facet_suggestions(facets.venues, prefix_q);
        case QualifierKind::Keyword:
            return filter_facet_suggestions(facets.keywords, prefix_q);
        case QualifierKind::Tag:
            return filter_facet_suggestions(facets.tags, prefix_q);
        case QualifierKind::Type:
            return filter_facet_suggestions(facets.types, prefix_q);
        case QualifierKind::Publisher:
            return filter_facet_suggestions(facets.publishers, prefix_q);
        case QualifierKind::Has: {
            struct Opt {
                const char* val;
                const char* desc;
            };
            static constexpr std::array<Opt, 9> kHasOpts{{
                {"pdf", "Has attached PDF path"},
                {"tex", "Has LaTeX source full text"},
                {"abstract", "Has non-empty abstract"},
                {"text", "Has extracted full text"},
                {"doi", "Has DOI"},
                {"arxiv", "Has arXiv ID"},
                {"embeddings", "Has semantic chunk/doc embeddings"},
                {"refs", "Has outgoing references"},
                {"citations", "Cited by other library documents"},
            }};
            std::vector<SearchCompleterPopup::Suggestion> out;
            for (const auto& o : kHasOpts) {
                const QString val_q = QString::fromLatin1(o.val);
                if (prefix_q.isEmpty() || val_q.contains(prefix_q, Qt::CaseInsensitive)) {
                    out.push_back(SearchCompleterPopup::Suggestion{
                        val_q, QString::fromLatin1(o.desc), val_q + QLatin1Char(' '), false});
                }
            }
            return out;
        }
        case QualifierKind::Is: {
            struct Opt {
                const char* val;
                const char* desc;
            };
            static constexpr std::array<Opt, 4> kIsOpts{{
                {"unresolved", "Enrichment failed or missing DOI/metadata"},
                {"pending", "Local extraction only, not yet enriched"},
                {"enriched", "Fully enriched metadata"},
                {"needs-review", "Unresolved or pending enrichment"},
            }};
            std::vector<SearchCompleterPopup::Suggestion> out;
            for (const auto& o : kIsOpts) {
                const QString val_q = QString::fromLatin1(o.val);
                if (prefix_q.isEmpty() || val_q.contains(prefix_q, Qt::CaseInsensitive)) {
                    out.push_back(SearchCompleterPopup::Suggestion{
                        val_q, QString::fromLatin1(o.desc), val_q + QLatin1Char(' '), false});
                }
            }
            return out;
        }
        case QualifierKind::Year: {
            const int max_y = facets.max_year.value_or(2025);
            const std::vector<std::pair<QString, QString>> candidates{
                {QString::number(max_y), QStringLiteral("Latest year in library")},
                {QString::number(max_y - 1), QStringLiteral("Previous year")},
                {QStringLiteral("%1..%2").arg(max_y - 5).arg(max_y),
                 QStringLiteral("Last 5 years")},
                {QStringLiteral(">=%1").arg(max_y - 5), QStringLiteral("From %1 onward").arg(max_y - 5)},
                {QStringLiteral("2010..2019"), QStringLiteral("2010s")},
                {QStringLiteral("<2010"), QStringLiteral("Before 2010")},
            };
            std::vector<SearchCompleterPopup::Suggestion> out;
            for (const auto& [val, desc] : candidates) {
                if (prefix_q.isEmpty() || val.contains(prefix_q, Qt::CaseInsensitive)) {
                    out.push_back(
                        SearchCompleterPopup::Suggestion{val, desc, val + QLatin1Char(' '), false});
                }
            }
            return out;
        }
        default:
            return {};
    }
}

}  // namespace mouse
