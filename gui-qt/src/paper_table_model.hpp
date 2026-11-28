#pragma once

#include "paper.hpp"

#include <QAbstractTableModel>
#include <vector>

namespace mouse {

/// Virtualized table model backing the bare-bones paper list.
class PaperTableModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        ColSimilarity = 0,
        ColYear,
        ColAuthors,
        ColTitle,
        ColVenue,
        ColCount
    };

    explicit PaperTableModel(QObject* parent = nullptr);

    void set_papers(std::vector<Paper> papers);

    [[nodiscard]] const Paper* paper_at(int row) const noexcept;

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    [[nodiscard]] QVariant headerData(int section,
                                      Qt::Orientation orientation,
                                      int role = Qt::DisplayRole) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    std::vector<Paper> papers_;
};

}  // namespace mouse
