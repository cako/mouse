#include "paper_table_model.hpp"

#include <algorithm>

namespace mouse {

PaperTableModel::PaperTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void PaperTableModel::set_papers(std::vector<Paper> papers) {
    beginResetModel();
    papers_ = std::move(papers);
    endResetModel();
}

const Paper* PaperTableModel::paper_at(int row) const noexcept {
    if (row < 0 || static_cast<std::size_t>(row) >= papers_.size()) {
        return nullptr;
    }
    return &papers_[static_cast<std::size_t>(row)];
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
                    const double pct = std::clamp(*paper->similarity, 0.0, 1.0) * 100.0;
                    return QStringLiteral("%1%").arg(pct, 0, 'f', 1);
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

    if (role == Qt::TextAlignmentRole) {
        if (index.column() == ColSimilarity) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        if (index.column() == ColYear) {
            return static_cast<int>(Qt::AlignCenter);
        }
    }

    if (role == Qt::ToolTipRole) {
        return QStringLiteral("%1\n%2").arg(paper->title, paper->file_path);
    }

    return {};
}

QVariant PaperTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
        case ColSimilarity:
            return QStringLiteral("Sim");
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
            if (a.similarity.has_value() != b.similarity.has_value()) {
                return a.similarity.has_value();
            }
            if (!a.similarity.has_value()) {
                return false;
            }
            return asc ? (*a.similarity < *b.similarity) : (*a.similarity > *b.similarity);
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

}  // namespace mouse
