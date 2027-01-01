#pragma once

#include "database.hpp"

#include <QFrame>
#include <QPointer>
#include <QString>
#include <array>
#include <string>
#include <string_view>

class QComboBox;
class QFont;
class QKeyEvent;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QToolButton;

namespace mouse {

/// Wayland-safe overlay panel for visually composing and editing multi-criteria search filters.
class SearchFilterPopover final : public QFrame {
    Q_OBJECT

public:
    explicit SearchFilterPopover(QWidget* parent = nullptr);

    void set_facets(const SearchFacets& facets);
    void open_for_query(QWidget* anchor, std::string_view current_query);
    void close_popover();
    void reposition(QWidget* anchor);
    void apply_font(const QFont& font);
    void refresh_theme_icons();

    [[nodiscard]] std::string build_updated_query(std::string_view existing_query) const;

signals:
    void apply_requested(const QString& new_query);
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class PillState { Off, Include, Exclude };

    struct TogglePill {
        const char* value = "";
        QToolButton* button = nullptr;
        QString base_label;
        PillState state = PillState::Off;
    };

    static void apply_has_pill_visual(TogglePill& pill);

    void clear_inputs();
    void apply_and_close();
    void populate_combo(QComboBox* combo, const std::vector<FacetValue>& values);
    QComboBox* make_facet_combo();
    QLineEdit* make_line_edit(const QString& placeholder);

    std::string base_query_;
    int max_library_year_ = 2025;
    QPointer<QWidget> last_anchor_;

    QWidget* header_widget_ = nullptr;
    QWidget* body_widget_ = nullptr;
    QWidget* footer_widget_ = nullptr;
    QScrollArea* scroll_area_ = nullptr;
    QToolButton* close_btn_ = nullptr;
    QPushButton* reset_btn_ = nullptr;
    QPushButton* clear_all_btn_ = nullptr;
    QPushButton* cancel_btn_ = nullptr;
    QPushButton* apply_btn_ = nullptr;

    QComboBox* author_combo_ = nullptr;
    QComboBox* venue_combo_ = nullptr;
    QLineEdit* year_from_ = nullptr;
    QLineEdit* year_to_ = nullptr;
    QToolButton* preset_5y_btn_ = nullptr;
    QToolButton* preset_2020_btn_ = nullptr;
    QToolButton* preset_pre2010_btn_ = nullptr;
    QComboBox* type_combo_ = nullptr;
    QComboBox* keyword_combo_ = nullptr;
    QComboBox* tag_combo_ = nullptr;
    QLineEdit* title_edit_ = nullptr;
    QLineEdit* text_edit_ = nullptr;
    QLineEdit* abstract_edit_ = nullptr;
    QLineEdit* exclude_edit_ = nullptr;
    QComboBox* cites_combo_ = nullptr;
    QComboBox* cited_by_combo_ = nullptr;

    std::array<TogglePill, 4> is_pills_{};
    std::array<TogglePill, 10> has_pills_{};
};

}  // namespace mouse
