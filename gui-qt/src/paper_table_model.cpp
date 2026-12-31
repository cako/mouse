#include "paper_table_model.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QColor>
#include <QRegularExpression>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QIcon>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTimeZone>
#include <algorithm>
#include <cmath>

namespace mouse {

namespace {

[[nodiscard]] QString strip_inline_html_tags(const QString& input) {
    if (!input.contains(QLatin1Char('<'))) {
        return input;
    }
    static const QRegularExpression tag_re(QStringLiteral("<[^>]*>"));
    QString out = input;
    out.remove(tag_re);
    return out.simplified();
}

[[nodiscard]] QDateTime parse_created_at_utc(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QDateTime dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (dt.isValid()) {
        dt.setTimeZone(QTimeZone::UTC);
        return dt;
    }
    dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(trimmed, Qt::ISODate);
    }
    if (!dt.isValid()) {
        return {};
    }
    if (dt.timeSpec() == Qt::LocalTime) {
        dt.setTimeZone(QTimeZone::UTC);
    }
    return dt.toUTC();
}

[[nodiscard]] QString format_added_time(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("-");
    }
    const QDateTime dt = parse_created_at_utc(trimmed);
    if (!dt.isValid()) {
        return trimmed;
    }
    const QDateTime local = dt.toLocalTime();
    const QDateTime now = QDateTime::currentDateTime();
    const qint64 days_ago = local.date().daysTo(now.date());
    if (days_ago == 0) {
        const qint64 secs_ago = local.secsTo(now);
        if (secs_ago >= 0 && secs_ago < 60) {
            return QStringLiteral("Just now");
        }
        if (secs_ago >= 0 && secs_ago < 3600) {
            return QStringLiteral("%1m ago").arg(secs_ago / 60);
        }
        return QStringLiteral("Today %1").arg(local.time().toString(QStringLiteral("HH:mm")));
    }
    if (days_ago == 1) {
        return QStringLiteral("Yesterday");
    }
    if (days_ago >= 2 && days_ago <= 6) {
        return QStringLiteral("Last %1").arg(local.date().toString(QStringLiteral("dddd")));
    }
    if (days_ago >= 7 && days_ago <= 13) {
        return QStringLiteral("Last week");
    }
    if (days_ago >= 14 && days_ago <= 29) {
        return QStringLiteral("%1 weeks ago").arg(days_ago / 7);
    }
    if (local.date().year() == now.date().year()) {
        return local.date().toString(QStringLiteral("MMM d"));
    }
    return local.date().toString(QStringLiteral("MMM d, yyyy"));
}

[[nodiscard]] QString format_added_tooltip(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    const QDateTime dt = parse_created_at_utc(trimmed);
    if (!dt.isValid()) {
        return trimmed;
    }
    return dt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

[[nodiscard]] bool is_first_visible_col(const QWidget* widget, int column) {
    if (column == PaperTableModel::ColSimilarity) {
        return true;
    }
    if (column == PaperTableModel::ColYear) {
        if (const auto* table = qobject_cast<const QTableView*>(widget)) {
            return table->isColumnHidden(PaperTableModel::ColSimilarity);
        }
        return true;
    }
    return false;
}

}  // namespace

PaperTableModel::PaperTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void PaperTableModel::set_papers(std::vector<Paper> papers) {
    beginResetModel();
    papers_ = std::move(papers);
    ++generation_;
    endResetModel();
}

void PaperTableModel::set_metric_header(const QString& label) {
    const QString next = label.isEmpty() ? QStringLiteral("Sim") : label;
    if (metric_header_ == next) {
        return;
    }
    metric_header_ = next;
    emit headerDataChanged(Qt::Horizontal, ColSimilarity, ColSimilarity);
}

const Paper* PaperTableModel::paper_at(int row) const noexcept {
    if (row < 0 || static_cast<std::size_t>(row) >= papers_.size()) {
        return nullptr;
    }
    return &papers_[static_cast<std::size_t>(row)];
}

int PaperTableModel::row_for_id(const QString& doc_id) const noexcept {
    for (std::size_t i = 0; i < papers_.size(); ++i) {
        if (papers_[i].id == doc_id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int PaperTableModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(papers_.size());
}

int PaperTableModel::columnCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return ColCount;
}

QVariant PaperTableModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid()) {
        return {};
    }
    const Paper* paper = paper_at(index.row());
    if (paper == nullptr) {
        return {};
    }

    if (role == Qt::DisplayRole) {
        switch (index.column()) {
            case ColSimilarity:
                if (paper->similarity.has_value()) {
                    const int pct = static_cast<int>(
                        std::lround(std::clamp(*paper->similarity, 0.0, 1.0) * 100.0));
                    return QStringLiteral("%1%").arg(pct);
                }
                if (paper->shared_count.has_value()) {
                    return QString::number(*paper->shared_count);
                }
                return QStringLiteral("-");
            case ColYear:
                return paper->year ? QString::number(*paper->year) : QStringLiteral("-");
            case ColTitle:
                return strip_inline_html_tags(paper->title);
            case ColAuthors:
                return paper->authors;
            case ColVenue:
                return paper->venue;
            case ColAdded:
                return format_added_time(paper->created_at);
            default:
                return {};
        }
    }

    if (role == Qt::ToolTipRole && index.column() == ColTitle) {
        QString resolved = paper->file_path.trimmed();
        if (resolved.startsWith(QLatin1String("~/"))) {
            resolved = QDir::homePath() + resolved.mid(1);
        }
        if (!resolved.isEmpty() && !QFileInfo::exists(resolved)) {
            return QStringLiteral("File missing on disk: %1\nRight-click to Relocate…")
                .arg(resolved);
        }
        return {};
    }

    if (role == Qt::ToolTipRole && index.column() == ColAdded) {
        const QString tip = format_added_tooltip(paper->created_at);
        return tip.isEmpty() ? QVariant{} : QVariant(tip);
    }

    if (role == RoleSimilarityScore && index.column() == ColSimilarity) {
        if (paper->similarity.has_value()) {
            return *paper->similarity;
        }
        return {};
    }

    if (role == RoleIsAiSimilarity && index.column() == ColSimilarity) {
        return paper->z_score.has_value() || paper->raw_similarity.has_value();
    }

    const ThemeTokens& t = ThemeManager::instance().tokens();

    if (role == Qt::DecorationRole && index.column() == ColTitle) {
        QString resolved = paper->file_path.trimmed();
        if (resolved.startsWith(QLatin1String("~/"))) {
            resolved = QDir::homePath() + resolved.mid(1);
        }
        if (!resolved.isEmpty() && !QFileInfo::exists(resolved)) {
            return icon(IconId::AlertTriangle, t.status_warning, 14);
        }
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            return icon(IconId::AlertTriangle, t.status_warning, 14);
        }
        if (resolved.isEmpty()) {
            return icon(IconId::FileText, t.text_muted, 14);
        }
        if (paper->enrichment_status == EnrichmentStatus::Pending) {
            return icon(IconId::CircleDot, t.status_neutral, 14);
        }
        return {};
    }

    if (role == Qt::ForegroundRole) {
        switch (index.column()) {
            case ColYear:
            case ColVenue:
            case ColAdded:
                return t.text_muted;
            case ColAuthors:
                return t.text_secondary;
            case ColTitle:
                if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
                    return t.status_warning;
                }
                if (paper->enrichment_status == EnrichmentStatus::Pending) {
                    return t.text_secondary;
                }
                return t.text_primary;
            default:
                break;
        }
    }

    if (role == Qt::TextAlignmentRole) {
        if (index.column() == ColSimilarity) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        if (index.column() == ColYear || index.column() == ColAdded) {
            return static_cast<int>(Qt::AlignCenter);
        }
    }

    return {};
}

QVariant PaperTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal) {
        return {};
    }
    if (role == Qt::TextAlignmentRole) {
        if (section == ColYear || section == ColSimilarity || section == ColAdded) {
            return static_cast<int>(Qt::AlignCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
        case ColSimilarity:
            return metric_header_;
        case ColYear:
            return QStringLiteral("Year");
        case ColTitle:
            return QStringLiteral("Title");
        case ColAuthors:
            return QStringLiteral("Authors");
        case ColVenue:
            return QStringLiteral("Venue");
        case ColAdded:
            return QStringLiteral("Added");
        default:
            return {};
    }
}

void PaperTableModel::sort(int column, Qt::SortOrder order) {
    if (papers_.empty()) {
        return;
    }

    layoutAboutToBeChanged();
    const bool asc = (order == Qt::AscendingOrder);

    if (column == ColAdded) {
        struct AddedKey {
            std::size_t idx = 0;
            bool valid = false;
            qint64 epoch_ms = 0;
        };
        const std::size_t n = papers_.size();
        std::vector<AddedKey> keys;
        keys.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            const QDateTime dt = parse_created_at_utc(papers_[i].created_at);
            keys.push_back(AddedKey{i, dt.isValid(), dt.isValid() ? dt.toMSecsSinceEpoch() : 0});
        }
        std::ranges::stable_sort(keys, [this, asc](const AddedKey& a, const AddedKey& b) {
            int cmp = 0;
            if (a.valid && b.valid) {
                cmp = (a.epoch_ms < b.epoch_ms) ? -1 : ((a.epoch_ms > b.epoch_ms) ? 1 : 0);
            } else if (a.valid != b.valid) {
                cmp = a.valid ? 1 : -1;
            } else {
                cmp = QString::compare(papers_[a.idx].created_at, papers_[b.idx].created_at,
                                       Qt::CaseInsensitive);
            }
            return asc ? (cmp < 0) : (cmp > 0);
        });
        std::vector<Paper> sorted;
        sorted.reserve(n);
        for (const AddedKey& k : keys) {
            sorted.push_back(std::move(papers_[k.idx]));
        }
        papers_ = std::move(sorted);
        ++generation_;
        layoutChanged();
        return;
    }

    std::ranges::stable_sort(papers_, [column, asc](const Paper& a, const Paper& b) {
        if (column == ColSimilarity) {
            if (a.similarity.has_value() || b.similarity.has_value()) {
                if (a.similarity.has_value() != b.similarity.has_value()) {
                    return a.similarity.has_value();
                }
                return asc ? (*a.similarity < *b.similarity) : (*a.similarity > *b.similarity);
            }
            if (a.shared_count.has_value() != b.shared_count.has_value()) {
                return a.shared_count.has_value();
            }
            if (!a.shared_count.has_value()) {
                return false;
            }
            return asc ? (*a.shared_count < *b.shared_count) : (*a.shared_count > *b.shared_count);
        }

        int cmp = 0;
        switch (column) {
            case ColYear: {
                const int ay = a.year.value_or(-1);
                const int by = b.year.value_or(-1);
                cmp = (ay < by) ? -1 : ((ay > by) ? 1 : 0);
                break;
            }
            case ColTitle:
                cmp = QString::compare(a.title, b.title, Qt::CaseInsensitive);
                break;
            case ColAuthors:
                cmp = QString::compare(a.authors, b.authors, Qt::CaseInsensitive);
                break;
            case ColVenue:
                cmp = QString::compare(a.venue, b.venue, Qt::CaseInsensitive);
                break;
            default:
                break;
        }
        return asc ? (cmp < 0) : (cmp > 0);
    });

    ++generation_;
    layoutChanged();
}

void PaperItemDelegate::ensure_font_cache(double pt) const {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (qFuzzyCompare(cached_pt_, pt) && cached_ui_fam_ == t.font_ui &&
        cached_mono_fam_ == t.font_mono) {
        return;
    }
    elide_cache_.clear();
    cached_pt_ = pt;
    cached_ui_fam_ = t.font_ui;
    cached_mono_fam_ = t.font_mono;

    const double base_pt = pt > 0.0 ? pt : -1.0;
    const double mono_small_pt = base_pt > 0.0 ? std::max(7.0, base_pt * 0.90) : -1.0;
    cached_base_font_ = ThemeManager::instance().ui_font(base_pt, QFont::Normal);
    cached_title_font_ = ThemeManager::instance().ui_font(base_pt, QFont::Medium);
    cached_mono_font_ = ThemeManager::instance().mono_font(base_pt);
    cached_mono_small_font_ = ThemeManager::instance().mono_font(mono_small_pt);

    cached_base_fm_ = QFontMetrics(cached_base_font_);
    cached_title_fm_ = QFontMetrics(cached_title_font_);
    cached_mono_fm_ = QFontMetrics(cached_mono_font_);
    cached_mono_small_fm_ = QFontMetrics(cached_mono_small_font_);
}

void PaperItemDelegate::initStyleOption(QStyleOptionViewItem* option,
                                        const QModelIndex& index) const {
    QStyledItemDelegate::initStyleOption(option, index);
    if (option == nullptr || !index.isValid()) {
        return;
    }
    const double pt = option->font.pointSizeF();
    ensure_font_cache(pt);

    if (index.column() == PaperTableModel::ColYear ||
        index.column() == PaperTableModel::ColSimilarity ||
        index.column() == PaperTableModel::ColAdded) {
        option->font = cached_mono_font_;
        option->fontMetrics = cached_mono_fm_;
    } else if (index.column() == PaperTableModel::ColTitle) {
        option->font = cached_title_font_;
        option->fontMetrics = cached_title_fm_;
    }
}

void PaperItemDelegate::paint(QPainter* painter,
                              const QStyleOptionViewItem& option,
                              const QModelIndex& index) const {
    if (!index.isValid()) {
        return;
    }

    const ThemeTokens& t = ThemeManager::instance().tokens();
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool active = (option.state & QStyle::State_Active) != 0;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;

    QColor bg = t.bg_surface;
    if (selected) {
        bg = active ? t.bg_selected : t.bg_selected_inactive;
    } else if (hovered) {
        bg = t.bg_hover;
    }
    painter->fillRect(option.rect, bg);

    if (!selected && !hovered) {
        painter->setPen(t.border_subtle);
        painter->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());
    }

    const int col = index.column();
    if (selected && is_first_visible_col(option.widget, col)) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(Qt::NoPen);
        painter->setBrush(t.accent);
        const QRectF accent_bar(option.rect.left() + 1.0, option.rect.top() + 7.0, 2.5,
                                std::max(6.0, option.rect.height() - 14.0));
        painter->drawRoundedRect(accent_bar, 1.25, 1.25);
        painter->restore();
    }

    const auto* model = qobject_cast<const PaperTableModel*>(index.model());
    const Paper* paper = (model != nullptr) ? model->paper_at(index.row()) : nullptr;
    if (paper == nullptr) {
        return;
    }

    ensure_font_cache(option.font.pointSizeF());
    QRect content = option.rect.adjusted(12, 0, -12, 0);
    if (content.width() <= 0) {
        return;
    }

    if (col == PaperTableModel::ColTitle) {
        if (paper->enrichment_status == EnrichmentStatus::Unresolved ||
            paper->enrichment_status == EnrichmentStatus::Pending) {
            constexpr int kDotSz = 7;
            const int dy = content.top() + (content.height() - kDotSz) / 2;
            const QColor dot_color = (paper->enrichment_status == EnrichmentStatus::Unresolved)
                                         ? t.status_warning
                                         : t.text_muted;
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            painter->setPen(Qt::NoPen);
            painter->setBrush(dot_color);
            painter->drawEllipse(content.left() + 1, dy, kDotSz, kDotSz);
            painter->restore();
            content.setLeft(content.left() + kDotSz + 9);
        }
    }

    if (content.width() <= 0) {
        return;
    }

    const QFont* cell_font = &cached_base_font_;
    const QFontMetrics* cell_fm = &cached_base_fm_;
    if (col == PaperTableModel::ColYear || col == PaperTableModel::ColSimilarity ||
        col == PaperTableModel::ColAdded) {
        cell_font = &cached_mono_small_font_;
        cell_fm = &cached_mono_small_fm_;
    } else if (col == PaperTableModel::ColTitle) {
        cell_font = &cached_title_font_;
        cell_fm = &cached_title_fm_;
    }

    QColor fg = t.text_primary;
    if (selected) {
        if (col == PaperTableModel::ColTitle &&
            paper->enrichment_status == EnrichmentStatus::Unresolved) {
            fg = t.status_warning;
        } else {
            fg = active ? t.text_selected : t.text_primary;
        }
    } else {
        switch (col) {
            case PaperTableModel::ColYear:
            case PaperTableModel::ColVenue:
            case PaperTableModel::ColAdded:
                fg = t.text_muted;
                break;
            case PaperTableModel::ColAuthors:
                fg = t.text_secondary;
                break;
            case PaperTableModel::ColTitle:
                if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
                    fg = t.status_warning;
                } else if (paper->enrichment_status == EnrichmentStatus::Pending) {
                    fg = t.text_secondary;
                } else {
                    fg = t.text_primary;
                }
                break;
            default:
                break;
        }
    }

    QString text;
    int align = Qt::AlignLeft | Qt::AlignVCenter;
    switch (col) {
        case PaperTableModel::ColSimilarity:
            text = paper->shared_count.has_value() ? QString::number(*paper->shared_count)
                                                   : QStringLiteral("-");
            align = Qt::AlignRight | Qt::AlignVCenter;
            break;
        case PaperTableModel::ColYear:
            text = paper->year ? QString::number(*paper->year) : QStringLiteral("-");
            align = Qt::AlignCenter;
            break;
        case PaperTableModel::ColAuthors:
            text = paper->authors;
            break;
        case PaperTableModel::ColTitle:
            text = strip_inline_html_tags(paper->title);
            break;
        case PaperTableModel::ColVenue:
            text = paper->venue;
            break;
        case PaperTableModel::ColAdded:
            text = format_added_time(paper->created_at);
            align = Qt::AlignCenter;
            break;
        default:
            break;
    }

    painter->setFont(*cell_font);
    painter->setPen(fg);
    if (col == PaperTableModel::ColYear || text.size() <= 4 ||
        text.size() * cell_fm->maxWidth() <= content.width()) {
        painter->drawText(content, align | Qt::TextSingleLine, text);
        return;
    }

    if (model != cached_model_ || model->generation() != cached_generation_) {
        elide_cache_.clear();
        cached_model_ = model;
        cached_generation_ = model->generation();
    }
    const std::uint64_t key =
        (static_cast<std::uint64_t>(index.row()) << 24) |
        (static_cast<std::uint64_t>(col & 0xF) << 20) |
        static_cast<std::uint64_t>(content.width() & 0xFFFFF);
    auto it = elide_cache_.constFind(key);
    if (it == elide_cache_.constEnd()) {
        if (elide_cache_.size() >= 512) {
            elide_cache_.clear();
        }
        it = elide_cache_.insert(key, cell_fm->elidedText(text, Qt::ElideRight, content.width()));
    }
    painter->drawText(content, align | Qt::TextSingleLine, it.value());
}

void SimilarityDelegate::ensure_mono_cache(double pt) const {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (qFuzzyCompare(cached_pt_, pt) && cached_mono_fam_ == t.font_mono) {
        return;
    }
    cached_pt_ = pt;
    cached_mono_fam_ = t.font_mono;
    const double mono_pt = pt > 0.0 ? std::max(7.0, pt * 0.90) : -1.0;
    cached_mono_font_ = ThemeManager::instance().mono_font(mono_pt);
    cached_mono_fm_ = QFontMetrics(cached_mono_font_);
}

void SimilarityDelegate::paint(QPainter* painter,
                               const QStyleOptionViewItem& option,
                               const QModelIndex& index) const {
    const QVariant score_var = index.data(PaperTableModel::RoleSimilarityScore);
    if (!score_var.isValid()) {
        PaperItemDelegate fallback;
        fallback.paint(painter, option, index);
        return;
    }

    const double score = std::clamp(score_var.toDouble(), 0.0, 1.0);
    const bool is_ai = index.data(PaperTableModel::RoleIsAiSimilarity).toBool();
    const ThemeTokens& t = ThemeManager::instance().tokens();
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool active = (option.state & QStyle::State_Active) != 0;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QColor bg = t.bg_surface;
    if (selected) {
        bg = active ? t.bg_selected : t.bg_selected_inactive;
    } else if (hovered) {
        bg = t.bg_hover;
    }
    painter->fillRect(option.rect, bg);

    if (!selected && !hovered) {
        painter->setPen(t.border_subtle);
        painter->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());
    }

    if (selected && is_first_visible_col(option.widget, index.column())) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(t.accent);
        const QRectF accent_bar(option.rect.left() + 1.0, option.rect.top() + 7.0, 2.5,
                                std::max(6.0, option.rect.height() - 14.0));
        painter->drawRoundedRect(accent_bar, 1.25, 1.25);
    }

    ensure_mono_cache(option.font.pointSizeF());
    const int label_w =
        std::max(34, cached_mono_fm_.horizontalAdvance(
                         is_ai ? QStringLiteral("100%") : QStringLiteral("~100%")) +
                         6);
    const int bar_h = 5;
    const int bar_y = option.rect.top() + (option.rect.height() - bar_h) / 2;
    const int bar_x = option.rect.left() + 8;
    const int bar_w = std::max(14, option.rect.width() - label_w - 18);
    const QRectF track_rect(bar_x, bar_y, bar_w, bar_h);

    if (is_ai) {
        QColor fill_color = t.status_neutral;
        if (score >= 0.65) {
            fill_color = t.status_success;
        } else if (score >= 0.40) {
            fill_color = t.status_info;
        } else if (score >= 0.20) {
            fill_color = t.status_warning;
        }

        const QColor track_color = t.is_dark ? QColor(255, 255, 255, 24) : t.border_subtle;
        painter->setPen(Qt::NoPen);
        painter->setBrush(track_color);
        painter->drawRoundedRect(track_rect, 2.5, 2.5);

        if (score > 0.005) {
            const double fill_w = std::max(3.0, static_cast<double>(bar_w) * score);
            const QRectF fill_rect(bar_x, bar_y, std::min(fill_w, static_cast<double>(bar_w)),
                                   bar_h);
            painter->setBrush(fill_color);
            painter->drawRoundedRect(fill_rect, 2.5, 2.5);
        }
    } else {
        // Lexical BM25 fallback: hollow warning-outlined track with a muted amber tint
        // so users can distinguish lexical matches from AI vector similarity at a glance.
        QColor outline_color = t.status_warning;
        outline_color.setAlpha(t.is_dark ? 150 : 170);

        if (score > 0.005) {
            QColor fill_tint = t.status_warning;
            fill_tint.setAlpha(t.is_dark ? 105 : 115);
            const double fill_w = std::max(3.0, static_cast<double>(bar_w) * score);
            const QRectF fill_rect(bar_x, bar_y, std::min(fill_w, static_cast<double>(bar_w)),
                                   bar_h);
            painter->setPen(Qt::NoPen);
            painter->setBrush(fill_tint);
            painter->drawRoundedRect(fill_rect, 2.5, 2.5);
        }

        painter->setPen(QPen(outline_color, 1.0));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(track_rect.adjusted(0.5, 0.5, -0.5, -0.5), 2.5, 2.5);
    }

    const QColor text_color = selected ? (active ? t.text_selected : t.text_primary)
                                       : (is_ai ? t.text_secondary : t.text_muted);
    painter->setPen(text_color);
    painter->setFont(cached_mono_font_);
    const QRect text_rect(bar_x + bar_w + 4, option.rect.top(),
                          std::max(26, option.rect.right() - (bar_x + bar_w + 10)),
                          option.rect.height());
    const int pct = static_cast<int>(std::lround(score * 100.0));
    const QString label =
        is_ai ? QStringLiteral("%1%").arg(pct) : QStringLiteral("~%1%").arg(pct);
    painter->drawText(text_rect, Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine, label);

    painter->restore();
}

}  // namespace mouse
