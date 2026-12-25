#pragma once

#include "paper.hpp"

#include <QAbstractTableModel>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QPointer>
#include <QString>
#include <QStyledItemDelegate>
#include <cstdint>
#include <vector>

namespace mouse {

/// Virtualized table model backing the paper list.
class PaperTableModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum CustomRole {
        RoleSimilarityScore = Qt::UserRole + 10,
        RoleIsAiSimilarity = Qt::UserRole + 11,
    };

    enum Column {
        ColSimilarity = 0,
        ColYear,
        ColAuthors,
        ColTitle,
        ColVenue,
        ColAdded,
        ColCount
    };

    explicit PaperTableModel(QObject* parent = nullptr);

    void set_papers(std::vector<Paper> papers);
    void set_metric_header(const QString& label);

    [[nodiscard]] const Paper* paper_at(int row) const noexcept;
    [[nodiscard]] int row_for_id(const QString& doc_id) const noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }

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
    std::uint64_t generation_ = 0;
};

/// Direct fast-path item delegate bypassing QStyleSheetStyle item matching on QTableView.
class PaperItemDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit PaperItemDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    void initStyleOption(QStyleOptionViewItem* option,
                         const QModelIndex& index) const override;
    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

private:
    void ensure_font_cache(double pt) const;

    mutable double cached_pt_ = -1.0;
    mutable QString cached_ui_fam_;
    mutable QString cached_mono_fam_;
    mutable QFont cached_base_font_;
    mutable QFont cached_title_font_;
    mutable QFont cached_mono_font_;
    mutable QFont cached_mono_small_font_;
    mutable QFontMetrics cached_base_fm_{cached_base_font_};
    mutable QFontMetrics cached_title_fm_{cached_title_font_};
    mutable QFontMetrics cached_mono_fm_{cached_mono_font_};
    mutable QFontMetrics cached_mono_small_fm_{cached_mono_small_font_};
    mutable QPointer<const PaperTableModel> cached_model_;
    mutable std::uint64_t cached_generation_ = 0;
    mutable QHash<std::uint64_t, QString> elide_cache_;
};

/// Draws a sleek horizontal pill bar + JetBrains Mono percentage inside `ColSimilarity` cells.
class SimilarityDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit SimilarityDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

private:
    void ensure_mono_cache(double pt) const;

    mutable double cached_pt_ = -1.0;
    mutable QString cached_mono_fam_;
    mutable QFont cached_mono_font_;
    mutable QFontMetrics cached_mono_fm_{cached_mono_font_};
};

}  // namespace mouse
