#pragma once

#ifdef MOUSE_HAS_QT_PDF
#include <QPdfSelection>
#include <QPdfView>
#else
#include <QWidget>
#endif

#include <QElapsedTimer>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <vector>

class QContextMenuEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;

namespace mouse {

#ifdef MOUSE_HAS_QT_PDF
/// QPdfView subclass adding interactive drag text selection, double-click word selection,
/// Ctrl+A page selection, Ctrl+C copy, and a selection context menu.
class SelectablePdfView final : public QPdfView {
    Q_OBJECT

public:
    explicit SelectablePdfView(QWidget* parent = nullptr);

    [[nodiscard]] bool has_selection() const noexcept;
    [[nodiscard]] QString selected_text() const;
    void copy_selection();
    void clear_selection();
    void select_current_page();

signals:
    void status_message(const QString& msg);
    void find_in_pdf_requested(const QString& text);
    void search_in_library_requested(const QString& text);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    struct PageGeometry {
        int page = 0;
        QRectF viewport_rect;
        double scale_x = 1.0;
        double scale_y = 1.0;
    };

    struct PageHit {
        int page = 0;
        QPointF page_pt;
    };

    struct PageSelection {
        int page = 0;
        QPdfSelection sel;
    };

    [[nodiscard]] std::vector<PageGeometry> compute_page_layout() const;
    [[nodiscard]] bool hit_test(const QPointF& vp_pos,
                                bool clamp_to_nearest,
                                PageHit& out) const;
    void update_drag_selection(const PageHit& cur);

    QPointF press_pos_vp_;
    int anchor_page_ = -1;
    QPointF anchor_pt_;
    bool dragging_ = false;
    QElapsedTimer double_click_timer_;
    int double_click_page_ = -1;
    QPointF double_click_pos_vp_;
    std::vector<PageSelection> selections_;
};
#else
class SelectablePdfView final : public QWidget {
    Q_OBJECT

public:
    explicit SelectablePdfView(QWidget* parent = nullptr) : QWidget(parent) {}
};
#endif

}  // namespace mouse
