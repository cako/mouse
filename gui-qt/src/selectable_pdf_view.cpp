#include "selectable_pdf_view.hpp"
#include "document_backend.hpp"
#include "theme.hpp"

#ifdef MOUSE_HAS_QT_PDF
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPolygonF>
#include <QScreen>
#include <QScrollBar>
#include <QStringList>
#include <QStyleHints>
#include <algorithm>
#include <cmath>

namespace mouse {

namespace {

[[nodiscard]] bool is_word_char(QChar ch) noexcept {
    return ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_');
}

}  // namespace

SelectablePdfView::SelectablePdfView(QWidget* parent) : QPdfView(parent) {
    setMouseTracking(true);
    if (viewport() != nullptr) {
        viewport()->setMouseTracking(true);
    }
    setFocusPolicy(Qt::StrongFocus);
}

bool SelectablePdfView::has_selection() const noexcept {
    for (const auto& entry : selections_) {
        if (entry.sel.isValid() && !entry.sel.text().isEmpty()) {
            return true;
        }
    }
    return false;
}

QString SelectablePdfView::selected_text() const {
    QStringList parts;
    for (const auto& entry : selections_) {
        if (entry.sel.isValid() && !entry.sel.text().isEmpty()) {
            parts.append(entry.sel.text());
        }
    }
    return parts.join(QStringLiteral("\n"));
}

void SelectablePdfView::copy_selection() {
    const QString text = selected_text();
    if (text.isEmpty()) {
        return;
    }
    QApplication::clipboard()->setText(text);
    emit status_message(QStringLiteral("Copied %1 characters").arg(text.size()));
}

void SelectablePdfView::clear_selection() {
    if (selections_.empty()) {
        return;
    }
    selections_.clear();
    anchor_page_ = -1;
    dragging_ = false;
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void SelectablePdfView::select_current_page() {
    QPdfDocument* doc = document();
    if (doc == nullptr || doc->status() != QPdfDocument::Status::Ready || doc->pageCount() <= 0) {
        return;
    }
    const int page =
        pageNavigator() ? std::clamp(pageNavigator()->currentPage(), 0, doc->pageCount() - 1) : 0;
    QPdfSelection all = doc->getAllText(page);
    selections_.clear();
    if (all.isValid() && !all.text().isEmpty()) {
        selections_.push_back(PageSelection{page, std::move(all)});
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

std::vector<SelectablePdfView::PageGeometry> SelectablePdfView::compute_page_layout() const {
    std::vector<PageGeometry> layout;
    QPdfDocument* doc = document();
    if (doc == nullptr || doc->status() != QPdfDocument::Status::Ready ||
        doc->pageCount() <= 0 || viewport() == nullptr) {
        return layout;
    }

    const int count = doc->pageCount();
    const QScreen* screen = QGuiApplication::primaryScreen();
    const double dpi = screen ? std::max(72.0, screen->logicalDotsPerInch()) : 96.0;
    const double screen_res = dpi / 72.0;

    const QMargins margins = documentMargins();
    const QSize vp_size = viewport()->size();
    const int avail_w = std::max(1, vp_size.width() - margins.left() - margins.right());
    const int avail_h = std::max(1, vp_size.height() - margins.top() - margins.bottom());

    int start_page = 0;
    int end_page = count - 1;
    if (pageMode() == PageMode::SinglePage) {
        const int cur =
            pageNavigator() ? std::clamp(pageNavigator()->currentPage(), 0, count - 1) : 0;
        start_page = cur;
        end_page = cur;
    }

    struct RawSize {
        int page = 0;
        QSize px_size;
        QSizeF pt_size;
    };
    std::vector<RawSize> sizes;
    sizes.reserve(static_cast<std::size_t>(end_page - start_page + 1));

    int max_page_w = 0;
    for (int p = start_page; p <= end_page; ++p) {
        const QSizeF pt = doc->pagePointSize(p);
        if (!pt.isValid() || pt.width() <= 0.0 || pt.height() <= 0.0) {
            continue;
        }
        QSize px;
        if (zoomMode() == ZoomMode::Custom) {
            px = (pt * zoomFactor() * screen_res).toSize();
        } else if (zoomMode() == ZoomMode::FitToWidth) {
            const int w = avail_w;
            const int h = static_cast<int>(std::lround(pt.height() * w / pt.width()));
            px = QSize(w, std::max(1, h));
        } else {
            px = pt.toSize().scaled(avail_w, avail_h, Qt::KeepAspectRatio);
        }
        px.setWidth(std::max(1, px.width()));
        px.setHeight(std::max(1, px.height()));
        max_page_w = std::max(max_page_w, px.width());
        sizes.push_back(RawSize{p, px, pt});
    }

    if (sizes.empty()) {
        return layout;
    }

    const int total_w = std::max(vp_size.width(), max_page_w + margins.left() + margins.right());
    const int content_w = total_w - margins.left() - margins.right();
    const int sx = horizontalScrollBar() ? horizontalScrollBar()->value() : 0;
    const int sy = verticalScrollBar() ? verticalScrollBar()->value() : 0;

    int y = margins.top();
    layout.reserve(sizes.size());
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const RawSize& rs = sizes[i];
        const double x = static_cast<double>(margins.left()) +
                         0.5 * static_cast<double>(content_w - rs.px_size.width()) -
                         static_cast<double>(sx);
        const double vp_y = static_cast<double>(y - sy);
        PageGeometry g;
        g.page = rs.page;
        g.viewport_rect = QRectF(x, vp_y, static_cast<double>(rs.px_size.width()),
                                 static_cast<double>(rs.px_size.height()));
        g.scale_x = static_cast<double>(rs.px_size.width()) / rs.pt_size.width();
        g.scale_y = static_cast<double>(rs.px_size.height()) / rs.pt_size.height();
        layout.push_back(g);

        y += rs.px_size.height() + pageSpacing();
    }
    return layout;
}

bool SelectablePdfView::hit_test(const QPointF& vp_pos,
                                 bool clamp_to_nearest,
                                 PageHit& out) const {
    const auto pages = compute_page_layout();
    if (pages.empty()) {
        return false;
    }

    const PageGeometry* chosen = nullptr;
    for (const PageGeometry& g : pages) {
        if (g.viewport_rect.contains(vp_pos)) {
            chosen = &g;
            break;
        }
    }

    if (chosen == nullptr) {
        if (!clamp_to_nearest) {
            return false;
        }
        double best_dist = 1e18;
        for (const PageGeometry& g : pages) {
            const double cx = std::clamp(vp_pos.x(), g.viewport_rect.left(), g.viewport_rect.right());
            const double cy = std::clamp(vp_pos.y(), g.viewport_rect.top(), g.viewport_rect.bottom());
            const double dx = vp_pos.x() - cx;
            const double dy = vp_pos.y() - cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 < best_dist) {
                best_dist = d2;
                chosen = &g;
            }
        }
    }

    if (chosen == nullptr || chosen->scale_x <= 0.0 || chosen->scale_y <= 0.0) {
        return false;
    }

    const double clamped_x =
        std::clamp(vp_pos.x(), chosen->viewport_rect.left(), chosen->viewport_rect.right());
    const double clamped_y =
        std::clamp(vp_pos.y(), chosen->viewport_rect.top(), chosen->viewport_rect.bottom());
    out.page = chosen->page;
    out.page_pt = QPointF((clamped_x - chosen->viewport_rect.left()) / chosen->scale_x,
                          (clamped_y - chosen->viewport_rect.top()) / chosen->scale_y);
    return true;
}

void SelectablePdfView::update_drag_selection(const PageHit& cur) {
    QPdfDocument* doc = document();
    if (doc == nullptr || anchor_page_ < 0) {
        return;
    }

    selections_.clear();
    if (cur.page == anchor_page_) {
        QPdfSelection sel = doc->getSelection(cur.page, anchor_pt_, cur.page_pt);
        if (sel.isValid() && !sel.text().isEmpty()) {
            selections_.push_back(PageSelection{cur.page, std::move(sel)});
        }
    } else {
        int start_page = anchor_page_;
        QPointF start_pt = anchor_pt_;
        int end_page = cur.page;
        QPointF end_pt = cur.page_pt;
        if (end_page < start_page) {
            std::swap(start_page, end_page);
            std::swap(start_pt, end_pt);
        }

        for (int p = start_page; p <= end_page; ++p) {
            const QSizeF pt_sz = doc->pagePointSize(p);
            if (p == start_page) {
                QPdfSelection s =
                    doc->getSelection(p, start_pt, QPointF(pt_sz.width(), pt_sz.height()));
                if (s.isValid() && !s.text().isEmpty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            } else if (p == end_page) {
                QPdfSelection s = doc->getSelection(p, QPointF(0.0, 0.0), end_pt);
                if (s.isValid() && !s.text().isEmpty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            } else {
                QPdfSelection s = doc->getAllText(p);
                if (s.isValid() && !s.text().isEmpty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            }
        }
    }

    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void SelectablePdfView::paintEvent(QPaintEvent* event) {
    QPdfView::paintEvent(event);
    if (selections_.empty() || viewport() == nullptr) {
        return;
    }

    const auto layout = compute_page_layout();
    if (layout.empty()) {
        return;
    }

    QColor highlight = ThemeManager::instance().tokens().accent;
    if (!highlight.isValid()) {
        highlight = palette().color(QPalette::Highlight);
    }
    highlight.setAlpha(90);

    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(highlight);

    for (const PageSelection& entry : selections_) {
        if (!entry.sel.isValid()) {
            continue;
        }
        const auto it = std::find_if(layout.begin(), layout.end(), [&entry](const PageGeometry& g) {
            return g.page == entry.page;
        });
        if (it == layout.end()) {
            continue;
        }
        const PageGeometry& geom = *it;
        const QList<QPolygonF> polys = entry.sel.bounds();
        for (const QPolygonF& poly : polys) {
            QPolygonF mapped;
            mapped.reserve(poly.size());
            for (const QPointF& pt : poly) {
                mapped.append(QPointF(geom.viewport_rect.left() + pt.x() * geom.scale_x,
                                      geom.viewport_rect.top() + pt.y() * geom.scale_y));
            }
            painter.drawPolygon(mapped);
        }
    }
}

void SelectablePdfView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        setFocus();
        PageHit hit;
        if (hit_test(event->position(), false, hit)) {
            const int dbl_interval =
                QGuiApplication::styleHints() != nullptr
                    ? QGuiApplication::styleHints()->mouseDoubleClickInterval()
                    : 400;
            const double max_drift =
                std::max(6.0, static_cast<double>(QApplication::startDragDistance()));
            QPdfDocument* doc = document();
            if (doc != nullptr && doc->status() == QPdfDocument::Status::Ready &&
                double_click_timer_.isValid() &&
                double_click_timer_.elapsed() <= dbl_interval &&
                hit.page == double_click_page_ &&
                (event->position() - double_click_pos_vp_).manhattanLength() <= max_drift) {
                double_click_timer_.invalidate();
                double_click_page_ = -1;
                anchor_page_ = -1;
                dragging_ = false;
                const QPdfSelection probe = doc->getSelection(
                    hit.page, hit.page_pt - QPointF(2.5, 2.5), hit.page_pt + QPointF(2.5, 2.5));
                if (probe.isValid() && probe.startIndex() >= 0) {
                    const QPdfSelection page_all = doc->getAllText(hit.page);
                    const auto [start, end] =
                        find_sentence_bounds(page_all.text(), probe.startIndex());
                    if (end > start) {
                        const QPdfSelection sentence =
                            doc->getSelectionAtIndex(hit.page, start, end - start);
                        selections_.clear();
                        if (sentence.isValid() && !sentence.text().isEmpty()) {
                            selections_.push_back(PageSelection{hit.page, sentence});
                        }
                        if (viewport() != nullptr) {
                            viewport()->update();
                        }
                    }
                }
                event->accept();
                return;
            }
            press_pos_vp_ = event->position();
            anchor_page_ = hit.page;
            anchor_pt_ = hit.page_pt;
            dragging_ = false;
            clear_selection();
            anchor_page_ = hit.page;
            anchor_pt_ = hit.page_pt;
        } else {
            clear_selection();
        }
    }
    QPdfView::mousePressEvent(event);
}

void SelectablePdfView::mouseMoveEvent(QMouseEvent* event) {
    if ((event->buttons() & Qt::LeftButton) != 0 && anchor_page_ >= 0) {
        if (!dragging_ && (event->position() - press_pos_vp_).manhattanLength() >= 4.0) {
            dragging_ = true;
        }
        if (dragging_) {
            PageHit hit;
            if (hit_test(event->position(), true, hit)) {
                update_drag_selection(hit);
            }
            if (viewport() != nullptr) {
                viewport()->setCursor(Qt::IBeamCursor);
            }
            event->accept();
            return;
        }
    }

    QPdfView::mouseMoveEvent(event);

    if (viewport() != nullptr) {
        PageHit hit;
        const bool over_page = hit_test(event->position(), false, hit);
        const Qt::CursorShape shape = viewport()->cursor().shape();
        if (over_page && shape == Qt::ArrowCursor) {
            viewport()->setCursor(Qt::IBeamCursor);
        } else if (!over_page && shape == Qt::IBeamCursor) {
            viewport()->unsetCursor();
        }
    }
}

void SelectablePdfView::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && dragging_) {
        dragging_ = false;
        anchor_page_ = -1;
        event->accept();
        return;
    }
    anchor_page_ = -1;
    QPdfView::mouseReleaseEvent(event);
}

void SelectablePdfView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QPdfView::mouseDoubleClickEvent(event);
        return;
    }
    QPdfDocument* doc = document();
    if (doc == nullptr || doc->status() != QPdfDocument::Status::Ready) {
        return;
    }

    PageHit hit;
    if (!hit_test(event->position(), false, hit)) {
        return;
    }

    const QPdfSelection probe =
        doc->getSelection(hit.page, hit.page_pt - QPointF(2.5, 2.5), hit.page_pt + QPointF(2.5, 2.5));
    if (!probe.isValid() || probe.startIndex() < 0) {
        return;
    }

    const QPdfSelection page_all = doc->getAllText(hit.page);
    const QString full = page_all.text();
    const int n = static_cast<int>(full.size());
    if (n == 0) {
        return;
    }

    int start = std::clamp(probe.startIndex(), 0, n - 1);
    int end = start + 1;
    while (start > 0 && is_word_char(full[start - 1])) {
        --start;
    }
    while (end < n && is_word_char(full[end])) {
        ++end;
    }

    const QPdfSelection word = doc->getSelectionAtIndex(hit.page, start, end - start);
    selections_.clear();
    if (word.isValid() && !word.text().isEmpty()) {
        selections_.push_back(PageSelection{hit.page, word});
    }
    double_click_timer_.start();
    double_click_page_ = hit.page;
    double_click_pos_vp_ = event->position();
    if (viewport() != nullptr) {
        viewport()->update();
    }
    event->accept();
}

void SelectablePdfView::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::Copy)) {
        if (has_selection()) {
            copy_selection();
            event->accept();
            return;
        }
    } else if (event->matches(QKeySequence::SelectAll)) {
        select_current_page();
        event->accept();
        return;
    } else if (event->key() == Qt::Key_Escape) {
        if (has_selection()) {
            clear_selection();
            event->accept();
            return;
        }
    }
    QPdfView::keyPressEvent(event);
}

void SelectablePdfView::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    QAction* copy_act = nullptr;
    QAction* find_act = nullptr;
    QAction* lib_act = nullptr;
    QAction* clear_act = nullptr;
    QAction* select_page_act = nullptr;

    const QString sel_text = selected_text().simplified();
    if (!sel_text.isEmpty()) {
        copy_act = menu.addAction(QStringLiteral("Copy (Ctrl+C)"));
        find_act = menu.addAction(QStringLiteral("Find Selected Text in PDF"));
        lib_act = menu.addAction(QStringLiteral("Search Selected Text in Library"));
        menu.addSeparator();
        clear_act = menu.addAction(QStringLiteral("Clear Selection"));
    } else {
        select_page_act = menu.addAction(QStringLiteral("Select Page Text (Ctrl+A)"));
    }

    QAction* chosen = menu.exec(event->globalPos());
    if (chosen == nullptr) {
        return;
    }
    if (chosen == copy_act) {
        copy_selection();
    } else if (chosen == find_act) {
        emit find_in_pdf_requested(sel_text.left(120));
    } else if (chosen == lib_act) {
        emit search_in_library_requested(sel_text.left(120));
    } else if (chosen == clear_act) {
        clear_selection();
    } else if (chosen == select_page_act) {
        select_current_page();
    }
}

}  // namespace mouse
#else
namespace mouse {
}  // namespace mouse
#endif
