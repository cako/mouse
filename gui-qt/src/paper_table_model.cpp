#include "paper_table_model.hpp"

#include <QApplication>
#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPolygonF>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <algorithm>
#include <cmath>

namespace mouse {

namespace {

[[nodiscard]] const QIcon& unresolved_icon() {
    static const QIcon icon = []() {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);

        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QPolygonF tri{QPointF{8.0, 2.0}, QPointF{14.3, 13.5}, QPointF{1.7, 13.5}};
        QPen border(QColor(0xB4, 0x53, 0x09), 1.15);
        border.setJoinStyle(Qt::RoundJoin);
        p.setPen(border);
        p.setBrush(QColor(0xF5, 0x9E, 0x0B));
        p.drawPolygon(tri);

        QPen bang(QColor(0x1F, 0x16, 0x08), 1.6, Qt::SolidLine, Qt::RoundCap);
        p.setPen(bang);
        p.drawLine(QPointF{8.0, 6.0}, QPointF{8.0, 9.6});
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x1F, 0x16, 0x08));
        p.drawEllipse(QPointF{8.0, 11.6}, 0.9, 0.9);
        return QIcon(pm);
    }();
    return icon;
}

[[nodiscard]] const QIcon& pending_icon() {
    static const QIcon icon = []() {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);

        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0x8A, 0x8F, 0x98), 1.4));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF{8.0, 8.0}, 4.5, 4.5);
        return QIcon(pm);
    }();
    return icon;
}

[[nodiscard]] bool is_dark_palette() {
    return QApplication::palette().color(QPalette::Window).lightness() < 128;
}

}  // namespace

PaperTableModel::PaperTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void PaperTableModel::set_papers(std::vector<Paper> papers) {
    beginResetModel();
    papers_ = std::move(papers);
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

    if (role == Qt::DecorationRole && index.column() == ColTitle) {
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            return unresolved_icon();
        }
        if (paper->enrichment_status == EnrichmentStatus::Pending) {
            return pending_icon();
        }
        return {};
    }

    if (role == Qt::ForegroundRole && index.column() == ColTitle) {
        const bool dark = is_dark_palette();
        if (paper->enrichment_status == EnrichmentStatus::Unresolved) {
            return dark ? QColor(0xF5, 0xB0, 0x41) : QColor(0xB4, 0x53, 0x09);
        }
        if (paper->enrichment_status == EnrichmentStatus::Pending) {
            return dark ? QColor(0xA8, 0xA2, 0x9E) : QColor(0x6B, 0x72, 0x80);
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
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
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

    layoutChanged();
}

void SimilarityDelegate::paint(QPainter* painter,
                               const QStyleOptionViewItem& option,
                               const QModelIndex& index) const {
    const QVariant score_var = index.data(PaperTableModel::RoleSimilarityScore);
    if (!score_var.isValid()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    const double score = std::clamp(score_var.toDouble(), 0.0, 1.0);
    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
    opt.text.clear();
    style->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, painter, opt.widget);

    const bool dark = is_dark_palette();
    QColor fill_color;
    if (score >= 0.65) {
        fill_color = dark ? QColor(0x2E, 0x9E, 0x6B) : QColor(0x16, 0xA3, 0x4A);
    } else if (score >= 0.40) {
        fill_color = dark ? QColor(0x3B, 0x82, 0xF6) : QColor(0x25, 0x63, 0xEB);
    } else if (score >= 0.20) {
        fill_color = QColor(0xD9, 0x77, 0x06);
    } else {
        fill_color = dark ? QColor(0x6B, 0x72, 0x80) : QColor(0x9C, 0xA3, 0xAF);
    }

    const int label_w = std::max(32, opt.fontMetrics.horizontalAdvance(QStringLiteral("100%")) + 4);
    const int bar_h = std::clamp(opt.rect.height() / 3, 6, 9);
    const int bar_y = opt.rect.top() + (opt.rect.height() - bar_h) / 2;
    const int bar_x = opt.rect.left() + 6;
    const int bar_w = std::max(14, opt.rect.width() - label_w - 14);
    const QRectF track_rect(bar_x, bar_y, bar_w, bar_h);

    const QColor track_color = dark ? QColor(255, 255, 255, 26) : QColor(0, 0, 0, 22);
    painter->setPen(Qt::NoPen);
    painter->setBrush(track_color);
    painter->drawRoundedRect(track_rect, 3.0, 3.0);

    if (score > 0.005) {
        const double fill_w = std::max(3.0, static_cast<double>(bar_w) * score);
        const QRectF fill_rect(bar_x, bar_y, std::min(fill_w, static_cast<double>(bar_w)), bar_h);
        painter->setBrush(fill_color);
        painter->drawRoundedRect(fill_rect, 3.0, 3.0);
    }

    const QColor text_color =
        (opt.state & QStyle::State_Selected)
            ? opt.palette.color(QPalette::HighlightedText)
            : opt.palette.color(QPalette::Text);
    painter->setPen(text_color);
    painter->setFont(opt.font);
    const QRect text_rect(bar_x + bar_w + 4, opt.rect.top(),
                          std::max(24, opt.rect.right() - (bar_x + bar_w + 8)),
                          opt.rect.height());
    painter->drawText(text_rect, Qt::AlignRight | Qt::AlignVCenter,
                      index.data(Qt::DisplayRole).toString());

    painter->restore();
}

}  // namespace mouse
