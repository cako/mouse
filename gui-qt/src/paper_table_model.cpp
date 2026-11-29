#include "paper_table_model.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QColor>
#include <QFont>
#include <QIcon>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <algorithm>
#include <cmath>

namespace mouse {

namespace {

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
                return paper->title;
            case ColAuthors:
                return paper->authors;
            case ColVenue:
                return paper->venue;
            default:
                return {};
        }
    }

    if (role == RoleSimilarityScore && index.column() == ColSimilarity) {
        if (paper->similarity.has_value()) {
            return *paper->similarity;
        }
        return {};
    }

    const ThemeTokens& t = ThemeManager::instance().tokens();

    if (role == Qt::DecorationRole && index.column() == ColTitle) {
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            return icon(IconId::AlertTriangle, t.status_warning, 14);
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
        if (index.column() == ColYear) {
            return static_cast<int>(Qt::AlignCenter);
        }
    }

    if (role == Qt::ToolTipRole) {
        QString tip = QStringLiteral("%1\n%2").arg(paper->title, paper->file_path);
        if (paper->similarity.has_value()) {
            const double s = std::clamp(*paper->similarity, 0.0, 1.0);
            const int pct = static_cast<int>(std::lround(s * 100.0));
            QString tier = QStringLiteral("Weak / distant");
            if (s >= 0.65) {
                tier = QStringLiteral("Very close");
            } else if (s >= 0.40) {
                tier = QStringLiteral("Close");
            } else if (s >= 0.20) {
                tier = QStringLiteral("Related");
            }
            if (paper->z_score.has_value()) {
                const double z = *paper->z_score;
                const QString z_str =
                    (z >= 0.0) ? QStringLiteral("+%1").arg(z, 0, 'f', 1)
                               : QString::number(z, 'f', 1);
                tip.append(QStringLiteral("\nMatch: %1% (%2 · %3σ above library avg)")
                               .arg(pct)
                               .arg(tier, z_str));
            } else {
                tip.append(QStringLiteral("\nLexical match: %1% (%2)").arg(pct).arg(tier));
            }
            if (paper->raw_similarity.has_value()) {
                tip.append(QStringLiteral("  |  Raw cosine: %1%")
                               .arg(*paper->raw_similarity * 100.0, 0, 'f', 1));
            }
        }
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            tip.append(QStringLiteral(
                "\nStatus: Unresolved (enrichment attempted — verify metadata)"));
        } else if (paper->enrichment_status == EnrichmentStatus::Pending) {
            tip.append(QStringLiteral(
                "\nStatus: Pending enrichment (local extraction only)"));
        }
        return tip;
    }

    return {};
}

QVariant PaperTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal) {
        return {};
    }
    if (role == Qt::TextAlignmentRole) {
        if (section == ColYear || section == ColSimilarity) {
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

    cached_base_font_ = ThemeManager::instance().ui_font(pt > 0.0 ? pt : -1.0, QFont::Normal);
    cached_title_font_ = ThemeManager::instance().ui_font(pt > 0.0 ? pt : -1.0, QFont::Medium);
    cached_mono_font_ = ThemeManager::instance().mono_font(pt > 0.0 ? pt : -1.0);

    cached_base_fm_ = QFontMetrics(cached_base_font_);
    cached_title_fm_ = QFontMetrics(cached_title_font_);
    cached_mono_fm_ = QFontMetrics(cached_mono_font_);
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
        index.column() == PaperTableModel::ColSimilarity) {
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

    painter->setPen(t.border_subtle);
    painter->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());

    const int col = index.column();
    if (selected && is_first_visible_col(option.widget, col)) {
        const QRect accent_bar(option.rect.left(), option.rect.top() + 3, 2,
                               std::max(4, option.rect.height() - 6));
        painter->fillRect(accent_bar, t.accent);
    }

    const auto* model = qobject_cast<const PaperTableModel*>(index.model());
    const Paper* paper = (model != nullptr) ? model->paper_at(index.row()) : nullptr;
    if (paper == nullptr) {
        return;
    }

    ensure_font_cache(option.font.pointSizeF());
    QRect content = option.rect.adjusted(8, 0, -8, 0);
    if (content.width() <= 0) {
        return;
    }

    if (col == PaperTableModel::ColTitle) {
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            constexpr int kIconSz = 14;
            const int iy = content.top() + (content.height() - kIconSz) / 2;
            icon(IconId::AlertTriangle, t.status_warning, kIconSz)
                .paint(painter, content.left(), iy, kIconSz, kIconSz);
            content.setLeft(content.left() + kIconSz + 6);
        } else if (paper->enrichment_status == EnrichmentStatus::Pending) {
            constexpr int kIconSz = 14;
            const int iy = content.top() + (content.height() - kIconSz) / 2;
            icon(IconId::CircleDot, t.status_neutral, kIconSz)
                .paint(painter, content.left(), iy, kIconSz, kIconSz);
            content.setLeft(content.left() + kIconSz + 6);
        }
    }

    if (content.width() <= 0) {
        return;
    }

    const QFont* cell_font = &cached_base_font_;
    const QFontMetrics* cell_fm = &cached_base_fm_;
    if (col == PaperTableModel::ColYear || col == PaperTableModel::ColSimilarity) {
        cell_font = &cached_mono_font_;
        cell_fm = &cached_mono_fm_;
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
            text = paper->title;
            break;
        case PaperTableModel::ColVenue:
            text = paper->venue;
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
    cached_mono_font_ = ThemeManager::instance().mono_font(pt > 0.0 ? pt : -1.0);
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

    painter->setPen(t.border_subtle);
    painter->drawLine(option.rect.bottomLeft(), option.rect.bottomRight());

    if (selected && is_first_visible_col(option.widget, index.column())) {
        const QRect accent_bar(option.rect.left(), option.rect.top() + 3, 2,
                               std::max(4, option.rect.height() - 6));
        painter->fillRect(accent_bar, t.accent);
    }

    QColor fill_color = t.status_neutral;
    if (score >= 0.65) {
        fill_color = t.status_success;
    } else if (score >= 0.40) {
        fill_color = t.status_info;
    } else if (score >= 0.20) {
        fill_color = t.status_warning;
    }

    ensure_mono_cache(option.font.pointSizeF());
    const int label_w = std::max(34, cached_mono_fm_.horizontalAdvance(QStringLiteral("100%")) + 4);
    const int bar_h = 5;
    const int bar_y = option.rect.top() + (option.rect.height() - bar_h) / 2;
    const int bar_x = option.rect.left() + 8;
    const int bar_w = std::max(14, option.rect.width() - label_w - 18);
    const QRectF track_rect(bar_x, bar_y, bar_w, bar_h);

    const QColor track_color = t.is_dark ? QColor(255, 255, 255, 24) : t.border_subtle;
    painter->setPen(Qt::NoPen);
    painter->setBrush(track_color);
    painter->drawRoundedRect(track_rect, 2.5, 2.5);

    if (score > 0.005) {
        const double fill_w = std::max(3.0, static_cast<double>(bar_w) * score);
        const QRectF fill_rect(bar_x, bar_y, std::min(fill_w, static_cast<double>(bar_w)), bar_h);
        painter->setBrush(fill_color);
        painter->drawRoundedRect(fill_rect, 2.5, 2.5);
    }

    const QColor text_color = selected ? (active ? t.text_selected : t.text_primary) : t.text_secondary;
    painter->setPen(text_color);
    painter->setFont(cached_mono_font_);
    const QRect text_rect(bar_x + bar_w + 4, option.rect.top(),
                          std::max(26, option.rect.right() - (bar_x + bar_w + 10)),
                          option.rect.height());
    const int pct = static_cast<int>(std::lround(score * 100.0));
    painter->drawText(text_rect, Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine,
                      QStringLiteral("%1%").arg(pct));

    painter->restore();
}

}  // namespace mouse
