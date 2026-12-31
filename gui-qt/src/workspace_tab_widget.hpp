#pragma once

#include <QTabBar>
#include <QWidget>

class QFont;
class QFrame;
class QIcon;
class QKeyEvent;
class QStackedWidget;
class QToolButton;

namespace mouse {

class PdfTabBar;

/// Workspace container with a pinned left Library tab and a scrollable strip of PDF tabs.
class WorkspaceTabWidget final : public QWidget {
    Q_OBJECT

public:
    explicit WorkspaceTabWidget(QWidget* parent = nullptr);

    void set_library_page(QWidget* page, const QString& label);
    void set_map_page(QWidget* page, const QString& label);
    int add_pdf_tab(QWidget* page, const QIcon& icon, const QString& label);
    void removeTab(int index);

    [[nodiscard]] int pdf_tab_offset() const;
    [[nodiscard]] bool is_pinned_index(int index) const;
    [[nodiscard]] int count() const;
    [[nodiscard]] int currentIndex() const;
    void setCurrentIndex(int index);

    [[nodiscard]] QWidget* widget(int index) const;
    [[nodiscard]] QWidget* currentWidget() const;
    [[nodiscard]] int indexOf(const QWidget* widget) const;

    void setTabIcon(int index, const QIcon& icon);
    void setTabToolTip(int index, const QString& tip);
    void setTabButton(int index, QTabBar::ButtonPosition pos, QWidget* widget);
    [[nodiscard]] QWidget* tabButton(int index, QTabBar::ButtonPosition pos) const;

    [[nodiscard]] QTabBar* pdf_tab_bar() const;
    [[nodiscard]] QToolButton* library_tab_button() const;
    [[nodiscard]] QToolButton* map_tab_button() const;

    void apply_ui_font(const QFont& font);

signals:
    void currentChanged(int index);
    void tabCloseRequested(int index);
    void tabMoved(int from, int to);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void activate_index(int index, bool ensure_tab_visible);
    void update_divider_visibility();
    void update_pinned_tab_metrics();

    QWidget* tab_strip_ = nullptr;
    QToolButton* library_btn_ = nullptr;
    QToolButton* map_btn_ = nullptr;
    QFrame* divider_ = nullptr;
    PdfTabBar* pdf_tab_bar_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    int current_index_ = -1;
};

}  // namespace mouse
