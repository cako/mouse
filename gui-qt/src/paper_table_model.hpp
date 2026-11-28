#pragma once

#include "paper.hpp"

#include <QAbstractTableModel>
#include <QStyledItemDelegate>
#include <vector>

namespace mouse {

/// Virtualized table model backing the paper list.
class PaperTableModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum CustomRole {
        RoleSimilarityScore = Qt::UserRole + 10,
    };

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
    void set_metric_header(const QString& label);

    [[nodiscard]] const Paper* paper_at(int row) const noexcept;
    [[nodiscard]] int row_for_id(const QString& doc_id) const noexcept;

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    [[nodiscard]] QVariant headerData(int section,
                                      Qt::Orientation orientation,
                                      int role = Qt::DisplayRole) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    std::vector<Paper> papers_;
    QString metric_header_ = QStringLiteral("Sim");
};

/// Draws a visual horizontal heat-bar + percentage inside `ColSimilarity` cells.
class SimilarityDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit SimilarityDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
};

}  // namespace mouse
