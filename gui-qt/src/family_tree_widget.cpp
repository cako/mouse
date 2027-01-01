#include "family_tree_widget.hpp"

#include "crossref.hpp"
#include "database.hpp"
#include "family_lookup.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QAction>
#include <QButtonGroup>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPointer>
#include <QRegularExpression>
#include <QScrollArea>
#include <QShortcut>
#include <QSplitter>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <utility>

namespace mouse {

namespace {

constexpr double kMargin = 28.0;
constexpr double kCardPadding = 10.0;
constexpr double kMinZoom = 0.2;
constexpr double kMaxZoom = 3.0;
constexpr std::size_t kMaxHistory = 50;

[[nodiscard]] QString direction_name(FamilyDirection direction) {
    return direction == FamilyDirection::Descendants ? QStringLiteral("descendants")
                                                     : QStringLiteral("ancestors");
}

/// Splits `text` into at most `max_lines` lines of `width`, eliding the last one.
[[nodiscard]] QStringList wrap_text(const QString& text,
                                    const QFont& font,
                                    double width,
                                    int max_lines) {
    if (text.isEmpty()) {
        return {};
    }
    QTextLayout layout(text, font);
    QStringList lines;
    layout.beginLayout();
    while (lines.size() < max_lines) {
        QTextLine line = layout.createLine();
        if (!line.isValid()) {
            break;
        }
        line.setLineWidth(width);
        if (lines.size() == max_lines - 1) {
            lines.append(QFontMetricsF(font).elidedText(text.mid(line.textStart()), Qt::ElideRight,
                                                        width));
        } else {
            lines.append(text.mid(line.textStart(), line.textLength()).trimmed());
        }
    }
    layout.endLayout();
    return lines;
}

[[nodiscard]] QPainterPath arrow_head(const QPointF& tip, double size, bool vertical) {
    QPainterPath head;
    head.moveTo(tip);
    if (vertical) {
        head.lineTo(tip.x() - size * 0.55, tip.y() - size);
        head.lineTo(tip.x() + size * 0.55, tip.y() - size);
    } else {
        head.lineTo(tip.x() - size, tip.y() - size * 0.55);
        head.lineTo(tip.x() - size, tip.y() + size * 0.55);
    }
    head.closeSubpath();
    return head;
}

/// The library stores surnames, references full names: "P. van Trier" becomes "van Trier".
[[nodiscard]] QString surname(const QString& name) {
    QStringList words = name.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    static const QRegularExpression initials(QStringLiteral("^(\\p{Lu}[.-]*){1,3}$"));
    static const QRegularExpression suffix(QStringLiteral("^(Jr|Sr|II|III)\\.?$"));
    while (words.size() > 1 &&
           (initials.match(words.back()).hasMatch() || suffix.match(words.back()).hasMatch())) {
        words.removeLast();
    }
    qsizetype first = std::max<qsizetype>(0, words.size() - 1);
    while (first > 0 && words[first - 1].front().isLower()) {
        --first;
    }
    return words.mid(first).join(QLatin1Char(' '));
}

/// The byline cut to `width`, shortening the names and never the year.
[[nodiscard]] QString elided_byline(const FamilyPaper& paper,
                                    const QFontMetricsF& metrics,
                                    double width) {
    const QString line = family_byline(paper);
    const QString year = paper.year ? QStringLiteral(", %1").arg(*paper.year) : QString();
    return metrics.elidedText(line.chopped(year.size()), Qt::ElideRight,
                              width - metrics.horizontalAdvance(year)) +
           year;
}

}  // namespace

QString family_byline(const FamilyPaper& paper) {
    QString authors = paper.authors;
    const bool cut_short = authors.contains(QStringLiteral("et al"));
    authors.remove(QRegularExpression(QStringLiteral("\\s*et al\\.?")));
    QStringList names = authors.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (!paper.in_library) {
        std::transform(names.begin(), names.end(), names.begin(), surname);
        names.removeAll(QString());
    }
    QString who;
    if (!names.isEmpty()) {
        who = names.front().trimmed();
        if (names.size() == 2 && !cut_short) {
            who += QStringLiteral(" and ") + names.back().trimmed();
        } else if (names.size() >= 2 || cut_short) {
            who += QStringLiteral(" et al.");
        }
    }
    if (who.isEmpty()) {
        who = QStringLiteral("Unknown author");
    }
    return paper.year ? QStringLiteral("%1, %2").arg(who).arg(*paper.year) : who;
}

// ---------------------------------------------------------------------------------------------
// FamilyTreeCanvas

FamilyTreeCanvas::FamilyTreeCanvas(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("familyTreeCanvas"));
    setAccessibleName(QStringLiteral("Family tree"));
    setMouseTracking(true);
    rebuild_fonts();
}

void FamilyTreeCanvas::apply_ui_font(const QFont& font) {
    setFont(font);
    rebuild_fonts();
    rebuild_layout();
    update();
}

void FamilyTreeCanvas::rebuild_fonts() {
    const double pt = font().pointSizeF() > 0.0 ? font().pointSizeF() : 10.0;
    title_font_ = font();
    title_font_.setPointSizeF(pt);
    byline_font_ = title_font_;
    byline_font_.setWeight(QFont::DemiBold);
    small_font_ = title_font_;
    small_font_.setPointSizeF(std::max(6.0, pt - 1.0));
    small_italic_font_ = small_font_;
    small_italic_font_.setItalic(true);
    button_font_ = small_font_;
    button_font_.setWeight(QFont::DemiBold);
}

void FamilyTreeCanvas::set_content(std::shared_ptr<const FamilyGraph> graph,
                                   std::vector<Side> sides,
                                   const QString& root_note) {
    graph_ = std::move(graph);
    root_note_ = root_note;
    sides_ = std::move(sides);
    message_.clear();
    rebuild_layout();
    update();
}

void FamilyTreeCanvas::set_orientation(FamilyOrientation orientation) {
    if (orientation_ == orientation) {
        return;
    }
    orientation_ = orientation;
    if (graph_) {
        rebuild_layout();
        update();
    }
}

void FamilyTreeCanvas::set_message(const QString& message) {
    message_ = message;
    update();
}

void FamilyTreeCanvas::set_selected_paper(const QString& id) {
    selected_paper_ = id;
    selected_links_.clear();
    update();
}

void FamilyTreeCanvas::set_selected_link(const QString& earlier, const QString& later) {
    selected_paper_.clear();
    selected_links_ = {{earlier, later}};
    update();
}

void FamilyTreeCanvas::set_selected_links(const std::vector<QPair<QString, QString>>& links) {
    selected_paper_.clear();
    selected_links_ = links;
    update();
}

void FamilyTreeCanvas::set_writing(const QString& earlier, const QString& later) {
    if (writing_earlier_ == earlier && writing_later_ == later) {
        return;
    }
    writing_earlier_ = earlier;
    writing_later_ = later;
    if (graph_) {
        rebuild_layout();
        update();
    }
}

FamilyTreeCanvas::Metrics FamilyTreeCanvas::metrics() const {
    const double em = QFontMetricsF(title_font_).height();
    if (orientation_ == FamilyOrientation::Vertical) {
        if (sides_.size() > 1) {
            return {em, em * 12.5, em * 6.8, em * 1.8, 3};
        }
        return {em, em * 14.5, em * 7.2, em * 2.2, 3};
    }
    if (sides_.size() > 1) {
        return {em, em * 11.0, em * 12.0, em * 2.0, 3};
    }
    return {em, em * 14.5, em * 14.0, em * 3.0, 3};
}

void FamilyTreeCanvas::rebuild_layout() {
    cards_.clear();
    buttons_.clear();
    arrows_.clear();
    notes_.clear();
    hovered_arrow_ = -1;
    if (!graph_ || sides_.empty()) {
        return;
    }
    for (const Side& side : sides_) {
        layout_side(side);
    }
    if (!root_note_.isEmpty() && !cards_.empty()) {
        const QRectF root = cards_.front().rect;
        const double em = metrics().em;
        notes_.push_back({QRectF(root.left() - em * 2.0, root.bottom() + em, root.width() + em * 4.0,
                                 em * 3.0),
                          root_note_, Qt::AlignHCenter | Qt::AlignTop});
    }

    // Keep the root anchored around world (0, 0) so expanding branches never jumps the camera.
    QRectF bounds;
    for (const Card& card : cards_) {
        bounds = bounds.united(card.rect);
    }
    for (const Button& button : buttons_) {
        bounds = bounds.united(button.rect);
    }
    for (const Note& note : notes_) {
        bounds = bounds.united(note.rect);
    }
    for (const Side& side : sides_) {
        add_arrows(side);
    }
    for (const Arrow& arrow : arrows_) {
        if (arrow.main && !arrow.text_rect.isEmpty()) {
            bounds = bounds.united(arrow.text_rect);
        }
    }
    bounds_ = bounds;
    if (!has_camera_ && !cards_.empty()) {
        center_on_root();
    }
}

void FamilyTreeCanvas::layout_side(const Side& side) {
    const bool forward = side.direction == FamilyDirection::Descendants;
    const bool vertical = orientation_ == FamilyOrientation::Vertical;
    const Metrics size = metrics();
    const double em = size.em;
    const double card_w = size.card_width;
    const QFontMetricsF title_fm(title_font_);
    const QFontMetricsF byline_fm(byline_font_);
    const QFontMetricsF small_fm(small_font_);
    const double base_h = 2.0 * kCardPadding + byline_fm.height() + 2.0 * title_fm.height() + 4.0;
    const double outside_h = base_h + small_fm.height() + 2.0;
    const double row_gap = em * 1.5;
    const double card_gap = em * 1.8;
    const double button_d = em * 1.7;

    if (vertical) {
        // Generation k sits k rows away from the root, below or above it.
        const double row_step = outside_h + size.column_gap;
        const auto row_center_y = [&](int generation) {
            return (forward ? 1.0 : -1.0) * generation * row_step;
        };

        double anchor_x = 0.0;
        for (std::size_t g = 0; g < side.visible.generations.size(); ++g) {
            const auto& row = side.visible.generations[g];
            const int generation = static_cast<int>(g);
            const int signed_generation = forward ? generation : -generation;
            const auto more = std::find_if(side.visible.more.begin(), side.visible.more.end(),
                                           [&](const auto& m) { return m.generation == generation; });

            const double total_w =
                static_cast<double>(row.size()) * card_w +
                static_cast<double>(row.size() > 0 ? row.size() - 1 : 0) * card_gap;
            double x = anchor_x - 0.5 * total_w;
            double next_anchor = anchor_x;
            const double cy = row_center_y(generation);
            double max_h = base_h;
            for (const auto& node : row) {
                const FamilyPaper* p = graph_->paper(node.id);
                if (p != nullptr && !p->in_library) {
                    max_h = outside_h;
                    break;
                }
            }
            const double y = cy - 0.5 * max_h;

            for (const auto& node : row) {
                const FamilyPaper* p = graph_->paper(node.id);
                if (p == nullptr) {
                    continue;
                }
                Card card;
                card.id = node.id;
                card.generation = signed_generation;
                card.outside = !p->in_library;
                card.is_root = generation == 0;
                const double ch = card.outside ? outside_h : base_h;
                card.rect = QRectF(x, cy - 0.5 * ch, card_w, ch);
                card.full_title = p->title;
                card.byline = elided_byline(*p, byline_fm, card_w - 2.0 * kCardPadding);
                card.title_lines = wrap_text(p->title, title_font_, card_w - 2.0 * kCardPadding, 2);

                if (node.branch_count > 0) {
                    Button button;
                    button.id = node.id;
                    button.direction = side.direction;
                    button.kind = node.is_open ? ButtonKind::Close : ButtonKind::Open;
                    button.text = node.is_open ? QStringLiteral("\u2212")
                                               : QStringLiteral("+%1").arg(node.branch_count);
                    const QString what = direction_name(side.direction);
                    button.tooltip =
                        node.is_open
                            ? QStringLiteral("Close these %1").arg(what)
                            : QStringLiteral("Show %1 more %2").arg(node.branch_count).arg(what);
                    const double bw = std::max(
                        button_d,
                        QFontMetricsF(button_font_).horizontalAdvance(button.text) + em * 0.8);
                    const double by =
                        forward ? card.rect.bottom() + 4.0 : card.rect.top() - 4.0 - button_d;
                    button.rect = QRectF(card.rect.center().x() - 0.5 * bw, by, bw, button_d);
                    buttons_.push_back(std::move(button));
                }
                if (node.is_open) {
                    next_anchor = card.rect.center().x();
                }
                x = card.rect.right() + card_gap;
                if (find_card(card.id) == nullptr) {
                    cards_.push_back(std::move(card));
                }
            }

            if (more != side.visible.more.end()) {
                Button button;
                button.id = more->id;
                button.direction = side.direction;
                button.kind = ButtonKind::More;
                button.text = QStringLiteral("+%1").arg(more->remaining);
                button.tooltip =
                    QStringLiteral("Show more of this generation (%1 left)").arg(more->remaining);
                const double bw = std::max(
                    button_d, QFontMetricsF(button_font_).horizontalAdvance(button.text) + em * 0.8);
                const double bx = x - 0.5 * card_gap;
                const double by = y + 0.5 * (max_h - button_d);
                button.rect = QRectF(bx, by, bw, button_d);
                buttons_.push_back(std::move(button));
                if (more->outside > 0) {
                    add_small_note(
                        more->outside == more->remaining
                            ? QStringLiteral("%1 more, not in your library").arg(more->remaining)
                            : QStringLiteral("%1 more, %2 not in your library")
                                  .arg(more->remaining)
                                  .arg(more->outside),
                        bx, by + button_d + 4.0);
                }
                x = bx + std::max(bw, card_w) + 0.5 * card_gap;
            }
            if (generation == 1) {
                layout_search(side, x, y);
            }
            anchor_x = next_anchor;
        }

        if (side.visible.generations.front().front().branch_count == 0) {
            const double cy = row_center_y(1);
            const double x = -0.5 * card_w;
            double y = cy - 0.5 * base_h;
            if (!side.empty_message.isEmpty()) {
                const double h = title_fm.lineSpacing() * 3.0;
                y = cy - 0.5 * h;
                notes_.push_back({QRectF(x, y, card_w, h), side.empty_message,
                                  Qt::AlignHCenter | Qt::AlignVCenter});
                y += h + 0.5 * row_gap;
            }
            layout_search(side, x, y);
        }
        return;
    }

    // Generation k sits k columns away from the root, to the right or to the left of it.
    const auto column_x = [&](int generation) {
        return (forward ? 1.0 : -1.0) * generation * (card_w + size.column_gap);
    };

    double anchor_y = 0.0;
    for (std::size_t g = 0; g < side.visible.generations.size(); ++g) {
        const auto& column = side.visible.generations[g];
        const int generation = static_cast<int>(g);
        const int signed_generation = forward ? generation : -generation;
        const auto more = std::find_if(side.visible.more.begin(), side.visible.more.end(),
                                       [&](const auto& m) { return m.generation == generation; });

        double total = 0.0;
        for (const auto& node : column) {
            const FamilyPaper* p = graph_->paper(node.id);
            total += (p == nullptr || p->in_library ? base_h : outside_h) + row_gap;
        }
        total -= row_gap;

        double y = anchor_y - 0.5 * total;
        double next_anchor = anchor_y;
        const double x = column_x(generation);
        for (const auto& node : column) {
            const FamilyPaper* p = graph_->paper(node.id);
            if (p == nullptr) {
                continue;
            }
            Card card;
            card.id = node.id;
            card.generation = signed_generation;
            card.outside = !p->in_library;
            card.is_root = generation == 0;
            card.rect = QRectF(x, y, card_w, card.outside ? outside_h : base_h);
            card.full_title = p->title;
            card.byline = elided_byline(*p, byline_fm, card_w - 2.0 * kCardPadding);
            card.title_lines = wrap_text(p->title, title_font_, card_w - 2.0 * kCardPadding, 2);

            if (node.branch_count > 0) {
                Button button;
                button.id = node.id;
                button.direction = side.direction;
                button.kind = node.is_open ? ButtonKind::Close : ButtonKind::Open;
                button.text = node.is_open ? QStringLiteral("\u2212")
                                           : QStringLiteral("+%1").arg(node.branch_count);
                const QString what = direction_name(side.direction);
                button.tooltip = node.is_open
                                     ? QStringLiteral("Close these %1").arg(what)
                                     : QStringLiteral("Show %1 more %2").arg(node.branch_count).arg(what);
                const double bw = std::max(
                    button_d, QFontMetricsF(button_font_).horizontalAdvance(button.text) + em * 0.8);
                const double bx = forward ? card.rect.right() + 4.0 : card.rect.left() - 4.0 - bw;
                button.rect =
                    QRectF(bx, card.rect.center().y() - 0.5 * button_d, bw, button_d);
                buttons_.push_back(std::move(button));
            }
            if (node.is_open) {
                next_anchor = card.rect.center().y();
            }
            y = card.rect.bottom() + row_gap;
            // The second side starts from the root card the first one has already placed.
            if (find_card(card.id) == nullptr) {
                cards_.push_back(std::move(card));
            }
        }
        if (more != side.visible.more.end()) {
            Button button;
            button.id = more->id;
            button.direction = side.direction;
            button.kind = ButtonKind::More;
            button.text = QStringLiteral("+%1").arg(more->remaining);
            button.tooltip = QStringLiteral("Show more of this generation (%1 left)").arg(more->remaining);
            const double bw = std::max(
                button_d, QFontMetricsF(button_font_).horizontalAdvance(button.text) + em * 0.8);
            button.rect = QRectF(x + 0.5 * (card_w - bw), y - 0.5 * row_gap, bw, button_d);
            y = button.rect.bottom() + 4.0;
            buttons_.push_back(std::move(button));
            if (more->outside > 0) {
                y = add_small_note(
                    more->outside == more->remaining
                        ? QStringLiteral("%1 more, not in your library").arg(more->remaining)
                        : QStringLiteral("%1 more, %2 not in your library")
                              .arg(more->remaining)
                              .arg(more->outside),
                    x, y);
            }
            y += 0.5 * row_gap;
        }
        if (generation == 1) {
            layout_search(side, x, y);
        }
        anchor_y = next_anchor;
    }

    if (side.visible.generations.front().front().branch_count == 0) {
        // An empty side keeps its column, with a note in place of the cards.
        const double x = column_x(1);
        double y = -0.5 * base_h;
        if (!side.empty_message.isEmpty()) {
            const double h = title_fm.lineSpacing() * 3.0;
            y = -0.5 * h;
            notes_.push_back({QRectF(x, y, card_w, h), side.empty_message,
                              Qt::AlignHCenter | Qt::AlignVCenter});
            y += h + 0.5 * row_gap;
        }
        layout_search(side, x, y);
    }
}

double FamilyTreeCanvas::add_small_note(const QString& text, double x, double y) {
    const Metrics size = metrics();
    const QRectF needed = QFontMetricsF(small_font_)
                              .boundingRect(QRectF(0.0, 0.0, size.card_width, 1000.0),
                                            Qt::AlignHCenter | Qt::TextWordWrap, text);
    notes_.push_back({QRectF(x, y, size.card_width, needed.height() + 2.0), text,
                      Qt::AlignHCenter | Qt::AlignTop, true});
    return notes_.back().rect.bottom();
}

void FamilyTreeCanvas::layout_search(const Side& side, double x, double y) {
    const Metrics size = metrics();
    if (!side.search.status.isEmpty()) {
        y = add_small_note(side.search.status, x, y) + 0.4 * size.em;
    }
    if (side.search.action.isEmpty()) {
        return;
    }
    const double inner = size.card_width - 1.2 * size.em;
    const QRectF needed = QFontMetricsF(button_font_)
                              .boundingRect(QRectF(0.0, 0.0, inner, 1000.0),
                                            Qt::AlignCenter | Qt::TextWordWrap, side.search.action);
    Button button;
    button.kind = ButtonKind::Search;
    button.direction = side.direction;
    button.text = side.search.action;
    button.tooltip = side.search.tooltip;
    button.rect = QRectF(x, y, size.card_width, needed.height() + 0.9 * size.em);
    buttons_.push_back(std::move(button));
}

void FamilyTreeCanvas::add_arrows(const Side& side) {
    const bool forward = side.direction == FamilyDirection::Descendants;
    const bool vertical = orientation_ == FamilyOrientation::Vertical;
    const QFontMetricsF small_fm(small_font_);
    const Metrics size = metrics();
    const double em = size.em;
    const double head = em * 0.55;
    const double bend = size.bend;

    for (const FamilyTreeView::Edge& edge : side.visible.edges) {
        const Card* earlier = find_card(edge.earlier);
        const Card* later = find_card(edge.later);
        const FamilyLink* link = graph_->link(edge.earlier, edge.later);
        if (earlier == nullptr || later == nullptr || link == nullptr) {
            continue;
        }
        Arrow arrow;
        arrow.earlier = edge.earlier;
        arrow.later = edge.later;
        arrow.main = edge.main;
        arrow.inferred = link->kind == FamilyLinkKind::Inferred;
        arrow.labelled = !link->label.isEmpty();
        arrow.abstract_only = family_label_from_abstract(*graph_, *link);
        arrow.text = link->label;
        if (edge.earlier == writing_earlier_ && edge.later == writing_later_) {
            arrow.text = QStringLiteral("writing...");
            arrow.labelled = false;
            arrow.abstract_only = false;
        }

        if (edge.main) {
            const QString& near_id = forward ? edge.earlier : edge.later;
            const Card& far_card = forward ? *later : *earlier;
            const QRectF hub = world_button_rect(near_id, ButtonKind::Close, side.direction);
            if (vertical) {
                const double x = far_card.rect.center().x();
                double label_top = 0.0;
                double label_bottom = 0.0;
                if (forward) {
                    const QPointF start(hub.center().x(), hub.bottom());
                    const QPointF tip(x, far_card.rect.top() - 2.0);
                    const QPointF knee(x, start.y() + bend);
                    arrow.path.moveTo(start);
                    arrow.path.cubicTo(QPointF(start.x(), start.y() + 0.6 * bend),
                                       QPointF(x, start.y() + 0.4 * bend), knee);
                    arrow.path.lineTo(x, tip.y() - head * 0.8);
                    arrow.head = arrow_head(tip, head, true);
                    label_top = knee.y();
                    label_bottom = tip.y() - head;
                } else {
                    const QPointF start(x, far_card.rect.bottom());
                    const QPointF tip(hub.center().x(), hub.top() - 2.0);
                    const QPointF knee(x, tip.y() - bend);
                    arrow.path.moveTo(start);
                    arrow.path.lineTo(knee);
                    arrow.path.cubicTo(QPointF(x, tip.y() - 0.4 * bend),
                                       QPointF(tip.x(), tip.y() - 0.6 * bend),
                                       QPointF(tip.x(), tip.y() - head * 0.8));
                    arrow.head = arrow_head(tip, head, true);
                    label_top = start.y();
                    label_bottom = knee.y();
                }
                const double w = size.card_width - em * 0.6;
                arrow.text_lines = wrap_text(arrow.text, small_font_, w, size.label_lines);
                const double h = small_fm.height() * static_cast<double>(arrow.text_lines.size());
                arrow.text_rect =
                    QRectF(x - 0.5 * w, 0.5 * (label_top + label_bottom - h), w, h);
            } else {
                const double y = far_card.rect.center().y();
                double label_left = 0.0;
                double label_right = 0.0;
                if (forward) {
                    const QPointF start(hub.right(), hub.center().y());
                    const QPointF tip(far_card.rect.left() - 2.0, y);
                    const QPointF knee(start.x() + bend, y);
                    arrow.path.moveTo(start);
                    arrow.path.cubicTo(QPointF(start.x() + 0.6 * bend, start.y()),
                                       QPointF(start.x() + 0.4 * bend, y), knee);
                    arrow.path.lineTo(tip.x() - head * 0.8, y);
                    arrow.head = arrow_head(tip, head, false);
                    label_left = knee.x();
                    label_right = tip.x() - head;
                } else {
                    // The far card's own +n button is on its other side, so this edge is free.
                    const QPointF start(far_card.rect.right(), y);
                    const QPointF tip(hub.left() - 2.0, hub.center().y());
                    const QPointF knee(tip.x() - bend, y);
                    arrow.path.moveTo(start);
                    arrow.path.lineTo(knee);
                    arrow.path.cubicTo(QPointF(tip.x() - 0.4 * bend, y),
                                       QPointF(tip.x() - 0.6 * bend, tip.y()),
                                       QPointF(tip.x() - head * 0.8, tip.y()));
                    arrow.head = arrow_head(tip, head, false);
                    label_left = start.x();
                    label_right = knee.x();
                }
                const double w = label_right - label_left - em * 0.6;
                arrow.text_lines = wrap_text(arrow.text, small_font_, w, size.label_lines);
                const double h = small_fm.height() * static_cast<double>(arrow.text_lines.size());
                arrow.text_rect = QRectF(label_left + em * 0.3, y - h - 4.0, w, h);
            }
        } else if (vertical) {
            // Faint links leave from slightly off-center, clear of the main shaft labels.
            const double shift = em * 1.4;
            if (earlier->generation == later->generation) {
                const double edge_y = forward ? earlier->rect.bottom() : earlier->rect.top();
                const double out = edge_y + (forward ? 1.0 : -1.0) * em * 2.6;
                const QPointF a(earlier->rect.center().x() + shift, edge_y);
                const QPointF b(later->rect.center().x() + shift, edge_y);
                arrow.path.moveTo(a);
                arrow.path.cubicTo(QPointF(a.x(), out), QPointF(b.x(), out), b);
            } else {
                const bool top_to_bottom = earlier->rect.top() < later->rect.top();
                const QPointF a(earlier->rect.center().x() + shift,
                                top_to_bottom ? earlier->rect.bottom() : earlier->rect.top());
                const QPointF b(later->rect.center().x() + shift,
                                top_to_bottom ? later->rect.top() : later->rect.bottom());
                const double mid = 0.5 * (a.y() + b.y());
                arrow.path.moveTo(a);
                arrow.path.cubicTo(QPointF(a.x(), mid), QPointF(b.x(), mid), b);
            }
        } else {
            // Faint links leave from the lower part of the cards, clear of the labels.
            const double drop = em * 1.2;
            if (earlier->generation == later->generation) {
                const double edge_x = forward ? earlier->rect.right() : earlier->rect.left();
                const double out = edge_x + (forward ? 1.0 : -1.0) * em * 3.2;
                const QPointF a(edge_x, earlier->rect.center().y() + drop);
                const QPointF b(edge_x, later->rect.center().y() + drop);
                arrow.path.moveTo(a);
                arrow.path.cubicTo(QPointF(out, a.y()), QPointF(out, b.y()), b);
            } else {
                const bool left_to_right = earlier->rect.left() < later->rect.left();
                const QPointF a(left_to_right ? earlier->rect.right() : earlier->rect.left(),
                                earlier->rect.center().y() + drop);
                const QPointF b(left_to_right ? later->rect.left() : later->rect.right(),
                                later->rect.center().y() + drop);
                const double mid = 0.5 * (a.x() + b.x());
                arrow.path.moveTo(a);
                arrow.path.cubicTo(QPointF(mid, a.y()), QPointF(mid, b.y()), b);
            }
        }
        QPainterPathStroker stroker;
        stroker.setWidth(edge.main ? 14.0 : 9.0);
        arrow.hit_area = stroker.createStroke(arrow.path);
        arrows_.push_back(std::move(arrow));
    }
}

QPointF FamilyTreeCanvas::world_to_screen(const QPointF& p) const noexcept {
    return QPointF(p.x() * zoom_ + pan_.x(), p.y() * zoom_ + pan_.y());
}

QPointF FamilyTreeCanvas::screen_to_world(const QPointF& p) const noexcept {
    const double inv_z = (zoom_ > 1e-9) ? (1.0 / zoom_) : 1.0;
    return QPointF((p.x() - pan_.x()) * inv_z, (p.y() - pan_.y()) * inv_z);
}

QRectF FamilyTreeCanvas::world_to_screen(const QRectF& r) const noexcept {
    if (r.isNull()) {
        return {};
    }
    return QRectF(world_to_screen(r.topLeft()), world_to_screen(r.bottomRight()));
}

QRectF FamilyTreeCanvas::world_button_rect(const QString& id,
                                           ButtonKind kind,
                                           FamilyDirection direction) const {
    for (const Button& button : buttons_) {
        if (button.id == id && button.kind == kind && button.direction == direction) {
            return button.rect;
        }
    }
    return {};
}

void FamilyTreeCanvas::center_on_root() {
    if (cards_.empty()) {
        return;
    }
    zoom_ = 1.0;
    const QPointF center = cards_.front().rect.center();
    pan_ = QPointF(0.5 * static_cast<double>(width()) - center.x() * zoom_,
                   0.5 * static_cast<double>(height()) - center.y() * zoom_);
    has_camera_ = true;
    last_size_ = size();
    update();
}

void FamilyTreeCanvas::fit_to_view() {
    if (bounds_.isNull() || width() <= 0 || height() <= 0) {
        return;
    }
    const double avail_w = std::max(1.0, static_cast<double>(width()) - 2.0 * kMargin);
    const double avail_h = std::max(1.0, static_cast<double>(height()) - 2.0 * kMargin);
    const double zx = avail_w / std::max(1.0, bounds_.width());
    const double zy = avail_h / std::max(1.0, bounds_.height());
    zoom_ = std::clamp(std::min(zx, zy), kMinZoom, 1.0);
    const QPointF center = bounds_.center();
    pan_ = QPointF(0.5 * static_cast<double>(width()) - center.x() * zoom_,
                   0.5 * static_cast<double>(height()) - center.y() * zoom_);
    has_camera_ = true;
    last_size_ = size();
    update();
}

void FamilyTreeCanvas::ensure_generation_visible(int generation) {
    QRectF world_rect;
    for (const Card& card : cards_) {
        if (card.generation == generation) {
            world_rect = world_rect.united(card.rect);
        }
    }
    if (world_rect.isNull()) {
        return;
    }
    const QRectF screen = world_to_screen(world_rect);
    const QRectF view(kMargin, kMargin, std::max(1.0, static_cast<double>(width()) - 2.0 * kMargin),
                      std::max(1.0, static_cast<double>(height()) - 2.0 * kMargin));
    double dx = 0.0;
    double dy = 0.0;
    if (screen.left() < view.left()) {
        dx = view.left() - screen.left();
    } else if (screen.right() > view.right()) {
        dx = view.right() - screen.right();
    }
    if (screen.top() < view.top()) {
        dy = view.top() - screen.top();
    } else if (screen.bottom() > view.bottom()) {
        dy = view.bottom() - screen.bottom();
    }
    if (std::abs(dx) > 0.5 || std::abs(dy) > 0.5) {
        pan_ += QPointF(dx, dy);
        update();
    }
}

const FamilyTreeCanvas::Card* FamilyTreeCanvas::find_card(const QString& id) const {
    const auto it =
        std::find_if(cards_.begin(), cards_.end(), [&](const Card& c) { return c.id == id; });
    return it == cards_.end() ? nullptr : &*it;
}

QRectF FamilyTreeCanvas::card_rect(const QString& id) const {
    const Card* card = find_card(id);
    return card == nullptr ? QRectF() : world_to_screen(card->rect);
}

QRectF FamilyTreeCanvas::button_rect(const QString& id,
                                     ButtonKind kind,
                                     FamilyDirection direction) const {
    return world_to_screen(world_button_rect(id, kind, direction));
}

QString FamilyTreeCanvas::arrow_text(const QString& earlier, const QString& later) const {
    for (const Arrow& arrow : arrows_) {
        if (arrow.earlier == earlier && arrow.later == later) {
            return arrow.text;
        }
    }
    return {};
}

QPointF FamilyTreeCanvas::arrow_point(const QString& earlier, const QString& later) const {
    for (const Arrow& arrow : arrows_) {
        if (arrow.earlier == earlier && arrow.later == later) {
            return world_to_screen(arrow.path.pointAtPercent(0.5));
        }
    }
    return {};
}

QRectF FamilyTreeCanvas::generation_rect(int generation) const {
    QRectF rect;
    for (const Card& card : cards_) {
        if (card.generation == generation) {
            rect = rect.united(card.rect);
        }
    }
    return world_to_screen(rect);
}

QString FamilyTreeCanvas::search_text() const {
    for (const Button& button : buttons_) {
        if (button.kind == ButtonKind::Search) {
            return button.text;
        }
    }
    return {};
}

QStringList FamilyTreeCanvas::note_texts() const {
    QStringList out;
    for (const Note& note : notes_) {
        out.append(note.text);
    }
    return out;
}

int FamilyTreeCanvas::card_at(const QPointF& pos) const {
    for (std::size_t i = 0; i < cards_.size(); ++i) {
        if (cards_[i].rect.contains(pos)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int FamilyTreeCanvas::button_at(const QPointF& pos) const {
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        if (buttons_[i].rect.contains(pos)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int FamilyTreeCanvas::arrow_at(const QPointF& pos) const {
    for (const bool main : {true, false}) {
        for (std::size_t i = 0; i < arrows_.size(); ++i) {
            const Arrow& arrow = arrows_[i];
            if (arrow.main == main &&
                (arrow.text_rect.contains(pos) || arrow.hit_area.contains(pos))) {
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

bool FamilyTreeCanvas::event(QEvent* event) {
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const QPointF pos = screen_to_world(QPointF(help->pos()));
        QString text;
        if (const int b = button_at(pos); b >= 0) {
            text = buttons_[static_cast<std::size_t>(b)].tooltip;
        } else if (const int c = card_at(pos); c >= 0) {
            text = cards_[static_cast<std::size_t>(c)].full_title;
        }
        if (text.isEmpty()) {
            QToolTip::hideText();
        } else {
            QToolTip::showText(help->globalPos(), text, this);
        }
        return true;
    }
    return QWidget::event(event);
}

void FamilyTreeCanvas::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (!has_camera_) {
        if (!cards_.empty()) {
            center_on_root();
        }
        last_size_ = size();
        return;
    }
    if (!last_size_.isEmpty()) {
        pan_ += QPointF(0.5 * static_cast<double>(width() - last_size_.width()),
                        0.5 * static_cast<double>(height() - last_size_.height()));
    }
    last_size_ = size();
}

void FamilyTreeCanvas::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    const ThemeTokens& t = ThemeManager::instance().tokens();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), t.bg_canvas);

    if (!message_.isEmpty()) {
        p.setFont(title_font_);
        p.setPen(t.text_muted);
        p.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, message_);
        return;
    }
    p.translate(pan_);
    p.scale(zoom_, zoom_);

    const auto is_selected = [this](const Arrow& a) {
        return std::any_of(selected_links_.begin(), selected_links_.end(),
                           [&](const auto& id) {
                               return id.first == a.earlier && id.second == a.later;
                           });
    };
    for (const bool main : {false, true}) {
        for (std::size_t i = 0; i < arrows_.size(); ++i) {
            const Arrow& arrow = arrows_[i];
            if (arrow.main != main) {
                continue;
            }
            const bool strong = is_selected(arrow) || static_cast<int>(i) == hovered_arrow_;
            QColor color = strong ? t.accent : (arrow.labelled ? t.text_secondary : t.text_muted);
            if (!main && !strong) {
                color = t.text_muted;
                color.setAlphaF(0.35F);
            }
            QPen pen(color, main ? (strong ? 2.2 : 1.5) : (strong ? 1.8 : 1.0));
            pen.setCapStyle(Qt::FlatCap);
            if (arrow.inferred) {
                pen.setDashPattern({5.0, 4.0});
            }
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawPath(arrow.path);
            if (main) {
                p.setPen(Qt::NoPen);
                p.setBrush(color);
                p.drawPath(arrow.head);
            }
        }
    }

    const double small_h = QFontMetricsF(small_font_).height();
    const bool vertical = orientation_ == FamilyOrientation::Vertical;
    for (std::size_t i = 0; i < arrows_.size(); ++i) {
        const Arrow& arrow = arrows_[i];
        if (!arrow.main) {
            continue;
        }
        if (vertical && !arrow.text_lines.isEmpty()) {
            double max_w = 0.0;
            const QFontMetricsF fm(arrow.labelled ? small_font_ : small_italic_font_);
            for (const QString& text : arrow.text_lines) {
                max_w = std::max(max_w, fm.horizontalAdvance(text));
            }
            const QRectF backdrop(arrow.text_rect.center().x() - 0.5 * max_w - 4.0,
                                  arrow.text_rect.top() - 1.0, max_w + 8.0,
                                  arrow.text_rect.height() + 2.0);
            p.setPen(Qt::NoPen);
            p.setBrush(t.bg_canvas);
            p.drawRoundedRect(backdrop, 3.0, 3.0);
        }
        const bool strong = is_selected(arrow) || static_cast<int>(i) == hovered_arrow_;
        p.setFont(arrow.labelled ? small_font_ : small_italic_font_);
        p.setPen(strong ? t.accent : (arrow.labelled ? t.text_primary : t.text_muted));
        QRectF line = arrow.text_rect;
        line.setHeight(small_h);
        for (const QString& text : arrow.text_lines) {
            p.drawText(line, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine, text);
            line.translate(0.0, small_h);
        }
        if (arrow.abstract_only) {
            p.setFont(small_italic_font_);
            p.setPen(t.text_muted);
            line.moveTop(arrow.text_rect.bottom() + (vertical ? 2.0 : 8.0));
            if (vertical) {
                const double abs_w =
                    QFontMetricsF(small_italic_font_)
                        .horizontalAdvance(QStringLiteral("from abstract only"));
                const QRectF backdrop(line.center().x() - 0.5 * abs_w - 4.0, line.top() - 1.0,
                                      abs_w + 8.0, small_h + 2.0);
                p.setPen(Qt::NoPen);
                p.setBrush(t.bg_canvas);
                p.drawRoundedRect(backdrop, 3.0, 3.0);
                p.setPen(t.text_muted);
            }
            p.drawText(line, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine,
                       QStringLiteral("from abstract only"));
        }
    }

    const double byline_h = QFontMetricsF(byline_font_).height();
    const double title_h = QFontMetricsF(title_font_).height();
    for (const Card& card : cards_) {
        const bool selected = card.id == selected_paper_;
        QPen border(selected || card.is_root ? t.accent : t.border_strong,
                    selected ? 2.2 : (card.is_root ? 1.6 : 1.0));
        p.setPen(border);
        // Hollow means "not in your library": only the canvas shows through.
        p.setBrush(card.outside ? t.bg_canvas : (card.is_root ? t.accent_subtle : t.bg_elevated));
        p.drawRoundedRect(card.rect, t.radius_lg, t.radius_lg);

        QRectF line = card.rect.adjusted(kCardPadding, kCardPadding, -kCardPadding, 0.0);
        line.setHeight(byline_h);
        p.setFont(byline_font_);
        p.setPen(card.outside ? t.text_secondary : t.text_primary);
        p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, card.byline);
        line.translate(0.0, byline_h + 4.0);
        line.setHeight(title_h);
        p.setFont(title_font_);
        p.setPen(t.text_secondary);
        for (const QString& text : card.title_lines) {
            p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, text);
            line.translate(0.0, title_h);
        }
        if (card.outside) {
            line = QRectF(card.rect.left() + kCardPadding,
                          card.rect.bottom() - kCardPadding - small_h,
                          card.rect.width() - 2.0 * kCardPadding, small_h);
            p.setFont(small_italic_font_);
            p.setPen(t.text_muted);
            p.drawText(line, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                       QStringLiteral("Not in your library"));
        }
    }

    p.setFont(button_font_);
    for (const Button& button : buttons_) {
        if (button.kind == ButtonKind::Search) {
            p.setPen(QPen(t.border_strong, 1.0));
            p.setBrush(t.bg_elevated);
            p.drawRoundedRect(button.rect, 6.0, 6.0);
            p.setPen(t.accent);
            const double inset = 0.6 * QFontMetricsF(title_font_).height();
            p.drawText(button.rect.adjusted(inset, 0.0, -inset, 0.0),
                       static_cast<int>(Qt::AlignCenter) | Qt::TextWordWrap, button.text);
            continue;
        }
        const bool open = button.kind == ButtonKind::Close;
        p.setPen(QPen(open ? t.border_strong : t.accent_border, 1.0));
        p.setBrush(open ? t.bg_elevated : t.accent_subtle);
        p.drawRoundedRect(button.rect, 0.5 * button.rect.height(), 0.5 * button.rect.height());
        p.setPen(open ? t.text_secondary : t.accent);
        p.drawText(button.rect, Qt::AlignCenter, button.text);
    }

    p.setPen(t.text_muted);
    for (const Note& note : notes_) {
        p.setFont(note.small ? small_font_ : title_font_);
        p.drawText(note.rect, static_cast<int>(note.alignment) | Qt::TextWordWrap, note.text);
    }
}

void FamilyTreeCanvas::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton && event->button() != Qt::MiddleButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    pressed_ = true;
    panning_ = event->button() == Qt::MiddleButton;
    if (panning_) {
        setCursor(Qt::ClosedHandCursor);
    }
    press_pos_ = event->position();
    last_mouse_pos_ = event->position();
    event->accept();
}

void FamilyTreeCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (pressed_) {
        const QPointF pos = event->position();
        if (!panning_ && (pos - press_pos_).manhattanLength() > 6.0) {
            panning_ = true;
            setCursor(Qt::ClosedHandCursor);
        }
        if (panning_) {
            const QPointF delta = pos - last_mouse_pos_;
            last_mouse_pos_ = pos;
            pan_ += delta;
            update();
        }
        event->accept();
        return;
    }
    const QPointF pos = screen_to_world(event->position());
    const bool on_button = button_at(pos) >= 0;
    const bool on_card = !on_button && card_at(pos) >= 0;
    const int arrow = on_button || on_card ? -1 : arrow_at(pos);
    if (on_button || on_card || arrow >= 0) {
        setCursor(Qt::PointingHandCursor);
    } else {
        unsetCursor();
    }
    if (arrow != hovered_arrow_) {
        hovered_arrow_ = arrow;
        update();
    }
    event->accept();
}

void FamilyTreeCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if ((event->button() != Qt::LeftButton && event->button() != Qt::MiddleButton) || !pressed_) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    pressed_ = false;
    unsetCursor();
    event->accept();
    if (std::exchange(panning_, false) || event->button() == Qt::MiddleButton) {
        return;
    }
    // Copy what was hit before emitting: the receiver may replace the whole layout.
    const QPointF pos = screen_to_world(event->position());
    if (const int b = button_at(pos); b >= 0) {
        const Button hit = buttons_[static_cast<std::size_t>(b)];
        switch (hit.kind) {
            case ButtonKind::Open: emit open_requested(hit.id, hit.direction); break;
            case ButtonKind::Close: emit close_requested(hit.id, hit.direction); break;
            case ButtonKind::More: emit more_requested(hit.id, hit.direction); break;
            case ButtonKind::Search: emit search_requested(); break;
        }
    } else if (const int c = card_at(pos); c >= 0) {
        const QString id = cards_[static_cast<std::size_t>(c)].id;
        emit paper_clicked(id);
    } else if (const int a = arrow_at(pos); a >= 0) {
        const QString earlier = arrows_[static_cast<std::size_t>(a)].earlier;
        const QString later = arrows_[static_cast<std::size_t>(a)].later;
        const bool toggle = event->modifiers().testFlag(Qt::ControlModifier);
        emit link_clicked(earlier, later, toggle);
    } else if (!event->modifiers().testFlag(Qt::ControlModifier)) {
        emit background_clicked();
    }
}

void FamilyTreeCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }
    const QPointF pos = screen_to_world(event->position());
    if (button_at(pos) < 0) {
        if (const int c = card_at(pos); c >= 0) {
            const QString id = cards_[static_cast<std::size_t>(c)].id;
            emit paper_double_clicked(id);
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void FamilyTreeCanvas::wheelEvent(QWheelEvent* event) {
    if (event == nullptr) {
        return;
    }
    const double delta = static_cast<double>(event->angleDelta().y());
    if (std::abs(delta) < 1e-6) {
        QWidget::wheelEvent(event);
        return;
    }
    const double factor = std::pow(1.15, delta / 120.0);
    const double next_zoom = std::clamp(zoom_ * factor, kMinZoom, kMaxZoom);
    if (std::abs(next_zoom - zoom_) < 1e-9) {
        event->accept();
        return;
    }
    const QPointF cursor = event->position();
    const QPointF world_before = screen_to_world(cursor);
    zoom_ = next_zoom;
    pan_.setX(cursor.x() - world_before.x() * zoom_);
    pan_.setY(cursor.y() - world_before.y() * zoom_);
    has_camera_ = true;
    update();
    event->accept();
}

void FamilyTreeCanvas::contextMenuEvent(QContextMenuEvent* event) {
    const QPointF pos = screen_to_world(QPointF(event->pos()));
    if (button_at(pos) >= 0) {
        event->ignore();
        return;
    }
    if (const int c = card_at(pos); c >= 0) {
        const QString id = cards_[static_cast<std::size_t>(c)].id;
        emit card_context_menu_requested(id, event->globalPos());
        event->accept();
        return;
    }
    if (const int a = arrow_at(pos); a >= 0) {
        const QString earlier = arrows_[static_cast<std::size_t>(a)].earlier;
        const QString later = arrows_[static_cast<std::size_t>(a)].later;
        emit link_context_menu_requested(earlier, later, event->globalPos());
        event->accept();
        return;
    }
    event->ignore();
}

void FamilyTreeCanvas::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    if (hovered_arrow_ >= 0) {
        hovered_arrow_ = -1;
        update();
    }
}

// ---------------------------------------------------------------------------------------------
// FamilyTreeTab

struct FamilyTreeTab::Loaded {
    std::shared_ptr<const FamilyGraph> graph;
    std::vector<FamilyOutsideRecord> lookups;
    QString error;
    QString warning;
    std::uint64_t labels_version = 0;
};

FamilyTreeTab::FamilyTreeTab(std::filesystem::path db_path, const QString& doc_id, QWidget* parent)
    : QWidget(parent),
      db_path_(std::move(db_path)),
      load_generation_(std::make_shared<std::atomic<std::uint64_t>>(0)) {
    setObjectName(QStringLiteral("familyTreeTab"));
    state_.root = doc_id;
    selected_paper_ = doc_id;
    worker_pool_ = new QThreadPool(this);
    worker_pool_->setMaxThreadCount(1);
    lookup_ = new FamilyLookup(this);
    text_finder_ = new FamilyLabeller(this);
    labeller_ = new FamilyLabeller(this);
    setup_ui();
    apply_theme();
    refresh_controls();
    reload();
}

FamilyTreeTab::~FamilyTreeTab() {
    load_generation_->fetch_add(1);
    lookup_->cancel();
    text_finder_->cancel();
    labeller_->cancel();
    worker_pool_->clear();
    worker_pool_->waitForDone();
}

void FamilyTreeTab::setup_ui() {
    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    auto* toolbar = new QFrame(this);
    toolbar->setObjectName(QStringLiteral("familyTreeToolbar"));
    auto* bar = new QHBoxLayout(toolbar);
    bar->setContentsMargins(10, 6, 10, 6);
    bar->setSpacing(8);

    const auto make_button = [toolbar](const QString& text, const QString& tip, bool checkable) {
        auto* button = new QToolButton(toolbar);
        button->setObjectName(QStringLiteral("familyTreeButton"));
        button->setText(text);
        button->setToolTip(tip);
        button->setCheckable(checkable);
        button->setAutoRaise(true);
        return button;
    };
    back_btn_ = make_button(QStringLiteral("Back"), QStringLiteral("Return to the previous view"),
                            false);
    back_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    both_btn_ = make_button(QStringLiteral("Both"),
                            QStringLiteral("Ancestors on one side, descendants on the other"), true);
    ancestors_btn_ = make_button(QStringLiteral("Ancestors"),
                                 QStringLiteral("Earlier papers this one builds on"), true);
    descendants_btn_ = make_button(QStringLiteral("Descendants"),
                                   QStringLiteral("Later papers that build on this one"), true);
    auto* directions = new QButtonGroup(this);
    directions->setExclusive(true);
    directions->addButton(both_btn_);
    directions->addButton(ancestors_btn_);
    directions->addButton(descendants_btn_);

    horizontal_btn_ =
        make_button(QStringLiteral("Horizontal"),
                    QStringLiteral("Ancestors on the left, descendants on the right"), true);
    vertical_btn_ = make_button(QStringLiteral("Vertical"),
                                QStringLiteral("Ancestors above, descendants below"), true);
    auto* orientations = new QButtonGroup(this);
    orientations->setExclusive(true);
    orientations->addButton(horizontal_btn_);
    orientations->addButton(vertical_btn_);
    fit_btn_ = make_button(QStringLiteral("Fit"),
                           QStringLiteral("Fit the whole tree into view"), false);

    setup_labelling(toolbar);
    label_link_btn_ = make_button(QString(), QString(), false);
    label_link_btn_->setObjectName(QStringLiteral("familyLabelLink"));
    label_link_btn_->hide();
    delete_label_btn_ = make_button(QStringLiteral("Delete label"),
                                    QStringLiteral("Remove the model-written label for this link"),
                                    false);
    delete_label_btn_->setObjectName(QStringLiteral("familyDeleteLabel"));
    delete_label_btn_->hide();

    status_label_ = new QLabel(toolbar);
    status_label_->setObjectName(QStringLiteral("topicMapStatus"));
    status_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    status_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    legend_btn_ = make_button(
        QStringLiteral("?"),
        QStringLiteral("Solid arrow: the later paper cites the earlier one.\n"
                       "Dashed arrow: no citation found, the link is inferred.\n"
                       "Faint line: another link between papers on the same side.\n"
                       "Hollow box: not in your library.\n"
                       "Scroll to zoom, drag to pan. Ctrl+A selects all connections; Esc clears.\n"
                       "Double-click a library paper to open it; right-click for more options."),
        false);
    legend_btn_->setObjectName(QStringLiteral("familyLegendButton"));

    bar->addWidget(back_btn_);
    bar->addSpacing(4);
    bar->addWidget(both_btn_);
    bar->addWidget(ancestors_btn_);
    bar->addWidget(descendants_btn_);
    bar->addSpacing(12);
    bar->addWidget(horizontal_btn_);
    bar->addWidget(vertical_btn_);
    bar->addWidget(fit_btn_);
    bar->addSpacing(12);
    bar->addWidget(label_btn_);
    bar->addWidget(label_menu_btn_);
    bar->addWidget(label_link_btn_);
    bar->addWidget(delete_label_btn_);
    bar->addWidget(status_label_, 1);
    bar->addWidget(legend_btn_);

    splitter_ = new QSplitter(Qt::Vertical, this);
    splitter_->setObjectName(QStringLiteral("familyTreeSplitter"));
    splitter_->setChildrenCollapsible(false);

    canvas_ = new FamilyTreeCanvas(splitter_);

    details_bar_ = new QFrame(splitter_);
    details_bar_->setObjectName(QStringLiteral("familyDetailsBar"));
    details_bar_->setMinimumHeight(72);
    auto* details_outer = new QVBoxLayout(details_bar_);
    details_outer->setContentsMargins(0, 0, 0, 0);
    details_outer->setSpacing(0);
    auto* details_scroll = new QScrollArea(details_bar_);
    details_scroll->setFrameShape(QFrame::NoFrame);
    details_scroll->setWidgetResizable(true);
    details_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* details_content = new QWidget(details_scroll);
    auto* details_layout = new QVBoxLayout(details_content);
    details_layout->setContentsMargins(16, 10, 12, 10);
    details_layout->setSpacing(4);
    auto* header_row = new QHBoxLayout();
    header_row->setSpacing(10);
    const auto make_label = [details_content](const char* name, bool selectable) {
        auto* label = new QLabel(details_content);
        label->setObjectName(QString::fromLatin1(name));
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        if (selectable) {
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        }
        return label;
    };
    panel_title_ = make_label("familyPanelTitle", true);
    panel_kind_ = make_label("familyPanelKind", false);
    panel_meta_ = make_label("familyPanelMeta", true);
    panel_body_ = make_label("familyPanelBody", true);
    panel_note_ = make_label("familyPanelNote", true);
    details_close_btn_ = new QToolButton(details_content);
    details_close_btn_->setObjectName(QStringLiteral("familyDetailsClose"));
    details_close_btn_->setText(QStringLiteral("\u00d7"));
    details_close_btn_->setToolTip(QStringLiteral("Close details"));
    details_close_btn_->setAutoRaise(true);
    header_row->addWidget(panel_kind_);
    header_row->addWidget(panel_title_, 1);
    header_row->addWidget(panel_meta_);
    header_row->addWidget(details_close_btn_);
    details_layout->addLayout(header_row);
    details_layout->addWidget(panel_body_);
    details_layout->addWidget(panel_note_);
    details_layout->addStretch(1);
    details_scroll->setWidget(details_content);
    details_outer->addWidget(details_scroll);
    details_bar_->hide();

    splitter_->addWidget(canvas_);
    splitter_->addWidget(details_bar_);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 0);

    root_layout->addWidget(toolbar);
    root_layout->addWidget(splitter_, 1);

    connect(back_btn_, &QToolButton::clicked, this, &FamilyTreeTab::go_back);
    connect(both_btn_, &QToolButton::clicked, this,
            [this]() { navigate_to(state_.root, FamilyShow::Both); });
    connect(ancestors_btn_, &QToolButton::clicked, this,
            [this]() { navigate_to(state_.root, FamilyShow::Ancestors); });
    connect(descendants_btn_, &QToolButton::clicked, this,
            [this]() { navigate_to(state_.root, FamilyShow::Descendants); });
    connect(horizontal_btn_, &QToolButton::clicked, this,
            [this]() { set_orientation(FamilyOrientation::Horizontal); });
    connect(vertical_btn_, &QToolButton::clicked, this,
            [this]() { set_orientation(FamilyOrientation::Vertical); });
    connect(fit_btn_, &QToolButton::clicked, canvas_, &FamilyTreeCanvas::fit_to_view);
    connect(details_close_btn_, &QToolButton::clicked, this, &FamilyTreeTab::hide_details_bar);
    connect(canvas_, &FamilyTreeCanvas::paper_clicked, this, &FamilyTreeTab::select_paper);
    connect(canvas_, &FamilyTreeCanvas::paper_double_clicked, this, [this](const QString& id) {
        const FamilyPaper* p = graph_ ? graph_->paper(id) : nullptr;
        if (p == nullptr) {
            return;
        }
        if (p->in_library) {
            emit paper_open_requested(id);
        } else {
            emit outside_paper_resolve_requested(*p);
        }
    });
    connect(canvas_, &FamilyTreeCanvas::link_clicked, this, &FamilyTreeTab::select_link);
    connect(canvas_, &FamilyTreeCanvas::background_clicked, this, &FamilyTreeTab::clear_selection);

    auto* select_all_shortcut = new QShortcut(QKeySequence::SelectAll, this);
    select_all_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(select_all_shortcut, &QShortcut::activated, this, &FamilyTreeTab::select_all_links);

    auto* clear_shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    clear_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(clear_shortcut, &QShortcut::activated, this, &FamilyTreeTab::clear_selection);
    connect(canvas_, &FamilyTreeCanvas::card_context_menu_requested, this,
            &FamilyTreeTab::show_card_menu);
    connect(canvas_, &FamilyTreeCanvas::link_context_menu_requested, this,
            &FamilyTreeTab::show_link_menu);
    connect(canvas_, &FamilyTreeCanvas::open_requested, this,
            [this](const QString& id, FamilyDirection direction) {
                FamilyTreeView& view = state_.view(direction);
                view.open(tree(direction), id);
                refresh_canvas();
                const int last = static_cast<int>(
                                     view.visible(*graph_, tree(direction)).generations.size()) - 1;
                scroll_to_generation(direction == FamilyDirection::Descendants ? last : -last);
            });
    connect(canvas_, &FamilyTreeCanvas::close_requested, this,
            [this](const QString& id, FamilyDirection direction) {
                state_.view(direction).close(id);
                refresh_canvas();
            });
    connect(canvas_, &FamilyTreeCanvas::more_requested, this,
            [this](const QString& id, FamilyDirection direction) {
                state_.view(direction).show_more(id);
                refresh_canvas();
            });
    connect(canvas_, &FamilyTreeCanvas::search_requested, this,
            [this]() {
                if (lookup_->is_running()) {
                    lookup_->cancel();
                    refresh_canvas();
                } else {
                    search_online();
                }
            });

    connect(label_link_btn_, &QToolButton::clicked, this, [this]() {
        if (selected_links_.size() > 1) {
            start_labelling(selected_links_to_label());
        } else {
            start_labelling({{selected_earlier_, selected_later_}});
        }
    });
    connect(delete_label_btn_, &QToolButton::clicked, this,
            [this]() { delete_label({selected_earlier_, selected_later_}); });

    connect(lookup_, &FamilyLookup::failed, this, &FamilyTreeTab::set_search_error);
    connect(lookup_, &FamilyLookup::finished, this, [this](const FamilyOutsideRecord& record) {
        if (save_family_outside(db_path_, record)) {
            reload();
        } else {
            set_search_error(QStringLiteral("Could not save what OpenAlex returned."));
        }
    });
}

void FamilyTreeTab::reload() {
    const std::uint64_t generation = load_generation_->fetch_add(1) + 1;
    if (!graph_) {
        canvas_->set_message(QStringLiteral("Reading the citations in your library..."));
    }
    const QPointer<FamilyTreeTab> self(this);
    worker_pool_->start([path = db_path_, generation, latest = load_generation_,
                         labels_version = labels_version_, self]() {
        if (latest->load() != generation) {
            return;
        }
        Loaded loaded;
        loaded.labels_version = labels_version;
        auto db = Database::open_readonly(path);
        auto graph = db ? db->load_citation_graph()
                        : std::expected<FamilyGraph, std::string>(std::unexpected(db.error()));
        if (!graph) {
            loaded.error = QString::fromStdString(graph.error());
        } else {
            if (const auto outside = db->load_outside_references(*graph); !outside) {
                loaded.warning = QString::fromStdString(outside.error());
            }
            loaded.lookups = load_family_outside(path);
            for (const FamilyOutsideRecord& record : loaded.lookups) {
                graph->add_outside(record);
            }
            if (const auto labels = load_family_labels(family_labels_path(path), *graph); !labels) {
                loaded.warning = labels.error();
            }
            if (const auto labels = load_family_model_labels(path, *graph); !labels) {
                loaded.warning = labels.error();
            }
            loaded.graph = std::make_shared<const FamilyGraph>(std::move(*graph));
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, generation, latest, loaded = std::move(loaded)]() {
                if (!self.isNull() && latest->load() == generation) {
                    self->apply_loaded(loaded);
                }
            },
            Qt::QueuedConnection);
    });
}

void FamilyTreeTab::apply_loaded(Loaded loaded) {
    if (!loaded.graph) {
        canvas_->set_message(QStringLiteral("Could not read the library: %1").arg(loaded.error));
        return;
    }
    const bool first = !graph_;
    graph_ = std::move(loaded.graph);
    warning_ = loaded.warning;
    lookups_ = std::move(loaded.lookups);
    // Papers may have gained text since.
    text_finder_->cancel();
    finding_.clear();
    has_text_.clear();
    find_error_.clear();
    rebuild_tree(!first);
    selected_paper_ = selected_paper_.isEmpty() ? state_.root : selected_paper_;
    canvas_->set_selected_paper(selected_paper_);
    show_paper_panel(false);
    if (loaded.labels_version != labels_version_) {
        reload();  // A label was saved while this was being read.
    }
}

void FamilyTreeTab::rebuild_tree(bool keep_view) {
    if (!graph_) {
        return;
    }
    if (graph_->paper(state_.root) == nullptr) {
        canvas_->set_message(QStringLiteral("This paper is no longer in your library."));
        refresh_controls();
        return;
    }
    if (state_.show == FamilyShow::Both) {
        trees_ = FamilyPair::build(*graph_, state_.root);
    } else {
        // Seen from one side only, a paper need not make room for the other side.
        const auto one_side = [this](FamilyDirection direction) {
            return shows(direction) ? FamilyTree::build(*graph_, state_.root, direction)
                                    : FamilyTree();
        };
        trees_ = {one_side(FamilyDirection::Ancestors), one_side(FamilyDirection::Descendants)};
    }
    for (const FamilyDirection direction :
         {FamilyDirection::Ancestors, FamilyDirection::Descendants}) {
        if (keep_view) {
            state_.view(direction).prune(tree(direction));
        } else {
            state_.view(direction).reset(tree(direction));
        }
    }
    refresh_canvas();
    if (state_.show == FamilyShow::Both) {
        center_on_root();
    } else {
        scroll_to_generation(0);
    }
    emit title_changed(QStringLiteral("Family: %1").arg(paper_name(state_.root)));
}

bool FamilyTreeTab::shows(FamilyDirection direction) const noexcept {
    return state_.show == FamilyShow::Both ||
           (state_.show == FamilyShow::Ancestors) == (direction == FamilyDirection::Ancestors);
}

const FamilyTree& FamilyTreeTab::tree(FamilyDirection direction) const noexcept {
    return direction == FamilyDirection::Ancestors ? trees_.ancestors : trees_.descendants;
}

QString FamilyTreeTab::empty_message(const std::vector<FamilyDirection>& sides) const {
    const QString no_references = QStringLiteral(
        "Mouse has no reference list for this paper. To look for one, right-click it in the "
        "Library and choose \"Enrich Metadata\".");
    const QString no_citing = QStringLiteral("Mouse knows no later paper citing this one.");
    if (sides.size() > 1) {
        return no_references + QStringLiteral("\n\n") + no_citing;
    }
    return sides.front() == FamilyDirection::Ancestors ? no_references : no_citing;
}

FamilyTreeCanvas::Search FamilyTreeTab::search_state() const {
    if (lookup_->is_running()) {
        return {QStringLiteral("Asking OpenAlex which papers cite this one..."),
                QStringLiteral("Stop searching"),
                {}};
    }
    FamilyTreeCanvas::Search search;
    search.action = QStringLiteral("Find more papers citing this (OpenAlex)");
    search.tooltip = QStringLiteral("Sends this paper's title or DOI to OpenAlex.");
    if (const FamilyOutsideRecord* saved = saved_lookup(); saved != nullptr) {
        const QStringList step = graph_->step(state_.root, FamilyDirection::Descendants);
        const auto found = std::count_if(step.cbegin(), step.cend(), [this](const QString& id) {
            return graph_->link(state_.root, id)->from_index;
        });
        search.status = found == 0 ? QStringLiteral("Nothing new found")
                                   : QStringLiteral("%1 found").arg(found);
        if (saved->total > static_cast<int>(saved->papers.size())) {
            search.status += QStringLiteral(" among the %1 most cited of %2")
                                 .arg(saved->papers.size())
                                 .arg(saved->total);
        }
        const QDateTime fetched = QDateTime::fromString(saved->fetched_at, Qt::ISODate);
        search.status += QStringLiteral(" on ") +
                         fetched.toLocalTime().date().toString(QStringLiteral("d MMM yyyy"));
        search.action = QStringLiteral("Search again");
    }
    if (search_error_root_ == state_.root) {
        search.status = search_error_;
    }
    return search;
}

void FamilyTreeTab::set_search_error(const QString& message) {
    search_error_ = message;
    search_error_root_ = state_.root;
    refresh_canvas();
}

void FamilyTreeTab::refresh_canvas() {
    if (!graph_ || graph_->paper(state_.root) == nullptr) {
        return;
    }
    std::vector<FamilyTreeCanvas::Side> sides;
    std::vector<FamilyDirection> empty;
    for (const FamilyDirection direction :
         {FamilyDirection::Ancestors, FamilyDirection::Descendants}) {
        if (!shows(direction)) {
            continue;
        }
        const FamilyTree& side = tree(direction);
        QString message;
        if (side.branches(side.root()).isEmpty()) {
            empty.push_back(direction);
            message = empty_message({direction});
        }
        sides.push_back({direction, state_.view(direction).visible(*graph_, side), message,
                         direction == FamilyDirection::Descendants ? search_state()
                                                                   : FamilyTreeCanvas::Search{}});
    }
    QString root_note;
    if (empty.size() == 2) {
        root_note = empty_message(empty);
        for (FamilyTreeCanvas::Side& side : sides) {
            side.empty_message.clear();
        }
    }
    shown_links_.clear();
    for (const FamilyTreeCanvas::Side& side : sides) {
        for (const FamilyTreeView::Edge& edge : side.visible.edges) {
            if (edge.main) {
                shown_links_.push_back({edge.earlier, edge.later});
            }
        }
    }
    canvas_->set_content(graph_, std::move(sides), root_note);
    find_links_with_text();
    refresh_controls();
}

void FamilyTreeTab::center_on_root() {
    canvas_->center_on_root();
}

void FamilyTreeTab::scroll_to_generation(int generation) {
    canvas_->ensure_generation_visible(generation);
}

void FamilyTreeTab::refresh_controls() {
    both_btn_->setChecked(state_.show == FamilyShow::Both);
    ancestors_btn_->setChecked(state_.show == FamilyShow::Ancestors);
    descendants_btn_->setChecked(state_.show == FamilyShow::Descendants);
    horizontal_btn_->setChecked(orientation_ == FamilyOrientation::Horizontal);
    vertical_btn_->setChecked(orientation_ == FamilyOrientation::Vertical);
    back_btn_->setEnabled(!history_.empty());

    status_label_->setText(graph_ ? summary_text() : QString());
    refresh_label_button();
}

void FamilyTreeTab::set_orientation(FamilyOrientation orientation) {
    if (orientation_ == orientation) {
        return;
    }
    orientation_ = orientation;
    canvas_->set_orientation(orientation_);
    refresh_controls();
    if (state_.show == FamilyShow::Both) {
        center_on_root();
    } else {
        scroll_to_generation(0);
    }
}

QString FamilyTreeTab::summary_text() const {
    if (!warning_.isEmpty()) {
        return warning_;
    }
    if (!label_note_.isEmpty()) {
        return label_note_;
    }
    QStringList counts;
    for (const FamilyDirection direction :
         {FamilyDirection::Ancestors, FamilyDirection::Descendants}) {
        if (shows(direction)) {
            counts << QStringLiteral("%1 %2")
                          .arg(tree(direction).papers_beyond_root().size())
                          .arg(direction_name(direction));
        }
    }
    return counts.join(QStringLiteral(", "));
}

void FamilyTreeTab::show_paper(const QString& doc_id, FamilyShow show) {
    navigate_to(doc_id, show);
}

void FamilyTreeTab::navigate_to(const QString& id, FamilyShow show) {
    if (id.isEmpty() || (id == state_.root && show == state_.show)) {
        refresh_controls();
        return;
    }
    if (lookup_->is_running() && id != state_.root) {
        lookup_->cancel();
    }
    history_.push_back(state_);
    if (history_.size() > kMaxHistory) {
        history_.erase(history_.begin());
    }
    const QString target = id;
    state_.root = target;
    state_.show = show;
    label_note_.clear();
    rebuild_tree(false);
    select_paper(target);
}

void FamilyTreeTab::go_back() {
    if (history_.empty()) {
        return;
    }
    if (lookup_->is_running() && history_.back().root != state_.root) {
        lookup_->cancel();
    }
    state_ = std::move(history_.back());
    history_.pop_back();
    label_note_.clear();
    rebuild_tree(true);
    select_paper(state_.root);
}

QString FamilyTreeTab::paper_name(const QString& id) const {
    const FamilyPaper* p = graph_ ? graph_->paper(id) : nullptr;
    return p == nullptr ? id : family_byline(*p);
}

void FamilyTreeTab::select_paper(const QString& id) {
    selected_paper_ = id;
    selected_earlier_.clear();
    selected_later_.clear();
    selected_links_.clear();
    canvas_->set_selected_paper(id);
    show_paper_panel();
}

void FamilyTreeTab::select_link(const QString& earlier, const QString& later, bool toggle) {
    selected_paper_.clear();
    const LinkId id(earlier, later);
    if (!toggle) {
        selected_links_ = {id};
    } else {
        const auto it = std::find(selected_links_.begin(), selected_links_.end(), id);
        if (it != selected_links_.end()) {
            selected_links_.erase(it);
        } else {
            selected_links_.push_back(id);
        }
    }
    if (selected_links_.empty()) {
        selected_earlier_.clear();
        selected_later_.clear();
        canvas_->set_selected_links({});
        hide_details_bar();
        refresh_link_actions();
        return;
    }
    selected_earlier_ = selected_links_.back().first;
    selected_later_ = selected_links_.back().second;
    canvas_->set_selected_links(selected_links_);
    show_link_panel();
}

void FamilyTreeTab::select_all_links() {
    if (shown_links_.empty()) {
        return;
    }
    selected_paper_.clear();
    selected_links_ = shown_links_;
    selected_earlier_ = selected_links_.back().first;
    selected_later_ = selected_links_.back().second;
    canvas_->set_selected_links(selected_links_);
    show_link_panel();
}

void FamilyTreeTab::clear_selection() {
    selected_paper_.clear();
    selected_earlier_.clear();
    selected_later_.clear();
    selected_links_.clear();
    canvas_->set_selected_links({});
    hide_details_bar();
    refresh_link_actions();
}

void FamilyTreeTab::show_card_menu(const QString& id, const QPoint& global_pos) {
    const FamilyPaper* p = graph_ ? graph_->paper(id) : nullptr;
    if (p == nullptr) {
        return;
    }
    const bool in_library = p->in_library;
    const QString doi = p->doi;
    select_paper(id);

    QMenu menu(this);
    const QPointer<FamilyTreeTab> self(this);
    if (id != state_.root) {
        connect(menu.addAction(QStringLiteral("Focus tree here")), &QAction::triggered, this,
                [self, id]() {
                    if (!self.isNull()) {
                        self->navigate_to(id, self->state_.show);
                    }
                });
    }
    if (in_library) {
        if (!menu.isEmpty()) {
            menu.addSeparator();
        }
        connect(menu.addAction(QStringLiteral("Open paper")), &QAction::triggered, this,
                [self, id]() {
                    if (!self.isNull()) {
                        emit self->paper_open_requested(id);
                    }
                });
        connect(menu.addAction(QStringLiteral("Show in Library")), &QAction::triggered, this,
                [self, id]() {
                    if (!self.isNull()) {
                        emit self->paper_reveal_in_library_requested(id);
                    }
                });
    } else if (!doi.isEmpty()) {
        connect(menu.addAction(QStringLiteral("Open web page")), &QAction::triggered, this,
                [self, doi]() {
                    if (!self.isNull()) {
                        emit self->web_page_requested(QUrl(QStringLiteral("https://doi.org/") + doi));
                    }
                });
    }
    if (menu.isEmpty()) {
        return;
    }
    menu.exec(global_pos);
}

void FamilyTreeTab::show_link_menu(const QString& earlier,
                                   const QString& later,
                                   const QPoint& global_pos) {
    const LinkId id(earlier, later);
    if (std::find(selected_links_.begin(), selected_links_.end(), id) == selected_links_.end()) {
        select_link(earlier, later, false);
    }
    const QPointer<FamilyTreeTab> self(this);
    if (selected_links_.size() > 1) {
        const std::vector<LinkId> targets = selected_links_to_label();
        if (targets.empty()) {
            return;
        }
        const bool any_unlabelled = std::any_of(targets.begin(), targets.end(), [this](const LinkId& l) {
            const FamilyLink* link = graph_ ? graph_->link(l.first, l.second) : nullptr;
            return link != nullptr && link->label.isEmpty() && !link->no_clear_connection;
        });
        QMenu menu(this);
        QAction* label_action = menu.addAction(
            (any_unlabelled ? QStringLiteral("Label %1 selected")
                            : QStringLiteral("Relabel %1 selected"))
                .arg(targets.size()));
        label_action->setEnabled(!job_);
        connect(label_action, &QAction::triggered, this, [self, targets]() {
            if (!self.isNull()) {
                self->start_labelling(targets);
            }
        });
        menu.exec(global_pos);
        return;
    }
    const FamilyLink* link = graph_ ? graph_->link(earlier, later) : nullptr;
    if (link == nullptr) {
        return;
    }
    const bool by_model = !link->model.isEmpty();
    const bool can_label = !has_hand_label(id) && has_text_.value(id, true);
    const bool can_delete = by_model && !link->label.isEmpty();
    if (!can_label && !can_delete) {
        return;
    }

    QMenu menu(this);
    if (can_label) {
        QAction* label_action = menu.addAction(
            !by_model                ? QStringLiteral("Label this connection")
            : link->label.isEmpty() ? QStringLiteral("Try again")
                                    : QStringLiteral("Relabel"));
        label_action->setEnabled(!job_);
        connect(label_action, &QAction::triggered, this, [self, id]() {
            if (!self.isNull()) {
                self->start_labelling({id});
            }
        });
    }
    if (can_delete) {
        QAction* delete_action = menu.addAction(QStringLiteral("Delete label"));
        delete_action->setEnabled(!job_);
        connect(delete_action, &QAction::triggered, this, [self, id]() {
            if (!self.isNull()) {
                self->delete_label(id);
            }
        });
    }
    menu.exec(global_pos);
}

void FamilyTreeTab::show_details_bar() {
    if (!details_bar_->isHidden()) {
        return;
    }
    const int total = std::max(splitter_->height(), last_details_height_ + 200);
    const int bottom = std::clamp(last_details_height_, 72, std::max(72, total / 2));
    details_bar_->show();
    splitter_->setSizes({total - bottom, bottom});
}

void FamilyTreeTab::hide_details_bar() {
    if (!details_bar_->isHidden() && details_bar_->height() >= 72) {
        last_details_height_ = details_bar_->height();
    }
    details_bar_->hide();
}

std::vector<FamilyTreeTab::LinkId> FamilyTreeTab::selected_links_to_label() const {
    std::vector<LinkId> unlabelled;
    std::vector<LinkId> relabellable;
    for (const LinkId& id : selected_links_) {
        const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
        if (link == nullptr || has_hand_label(id) || !has_text_.value(id, false)) {
            continue;
        }
        if (link->label.isEmpty() && !link->no_clear_connection) {
            unlabelled.push_back(id);
        } else {
            relabellable.push_back(id);
        }
    }
    return !unlabelled.empty() ? unlabelled : relabellable;
}

void FamilyTreeTab::refresh_link_actions() {
    if (selected_links_.size() > 1) {
        const std::vector<LinkId> targets = selected_links_to_label();
        const bool any_unlabelled =
            std::any_of(targets.begin(), targets.end(), [this](const LinkId& id) {
                const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
                return link != nullptr && link->label.isEmpty() && !link->no_clear_connection;
            });
        label_link_btn_->setVisible(!targets.empty());
        label_link_btn_->setEnabled(!job_ && !targets.empty());
        if (!targets.empty()) {
            label_link_btn_->setText(
                (any_unlabelled ? QStringLiteral("Label %1 selected")
                                : QStringLiteral("Relabel %1 selected"))
                    .arg(targets.size()));
            label_link_btn_->setToolTip(label_btn_->toolTip());
        }
        delete_label_btn_->hide();
        return;
    }
    const FamilyLink* link =
        (graph_ && !selected_earlier_.isEmpty() && !selected_later_.isEmpty())
            ? graph_->link(selected_earlier_, selected_later_)
            : nullptr;
    if (link == nullptr) {
        label_link_btn_->hide();
        delete_label_btn_->hide();
        return;
    }
    const LinkId id(link->earlier, link->later);
    const bool by_model = !link->model.isEmpty();
    label_link_btn_->setVisible(!has_hand_label(id) && has_text_.value(id, true));
    label_link_btn_->setEnabled(!job_);
    label_link_btn_->setText(!by_model                ? QStringLiteral("Label this connection")
                             : link->label.isEmpty() ? QStringLiteral("Try again")
                                                     : QStringLiteral("Relabel"));
    label_link_btn_->setToolTip(label_btn_->toolTip());
    delete_label_btn_->setVisible(by_model && !link->label.isEmpty());
    delete_label_btn_->setEnabled(!job_);
}

void FamilyTreeTab::show_paper_panel(bool open_bar) {
    const FamilyPaper* p = graph_ ? graph_->paper(selected_paper_) : nullptr;
    const bool known = p != nullptr;
    const bool in_library = known && p->in_library;
    panel_kind_->setText(!known ? QString()
                                : (in_library ? QStringLiteral("In your library")
                                              : QStringLiteral("Not in your library")));
    panel_title_->setText(known ? p->title : QString());
    panel_meta_->setText(known ? family_byline(*p) : QString());

    panel_body_->hide();
    panel_note_->hide();
    label_link_btn_->hide();
    delete_label_btn_->hide();
    if (!known) {
        hide_details_bar();
        return;
    }
    if (open_bar) {
        show_details_bar();
    } else if (details_bar_->isHidden()) {
        return;
    }
    if (!in_library && p->reference_row.isEmpty()) {
        show_abstract(p->abstract_text);
    } else {
        read_stored_abstract(*p);
    }
}

void FamilyTreeTab::show_link_panel() {
    if (selected_links_.size() > 1) {
        const std::size_t eligible = selected_links_to_label().size();
        panel_kind_->setText(QStringLiteral("Selection"));
        panel_title_->setText(QStringLiteral("%1 connections selected").arg(selected_links_.size()));
        panel_meta_->setText(eligible > 0 ? QStringLiteral("%1 ready to label").arg(eligible)
                                          : QStringLiteral("None ready to label"));
        panel_body_->hide();
        panel_note_->hide();
        show_details_bar();
        refresh_link_actions();
        return;
    }
    const FamilyLink* link = graph_ ? graph_->link(selected_earlier_, selected_later_) : nullptr;
    if (link == nullptr) {
        refresh_link_actions();
        return;
    }
    panel_kind_->setText(QStringLiteral("%1 \u2192 %2")
                             .arg(paper_name(link->earlier), paper_name(link->later)));
    const bool by_model = !link->model.isEmpty();
    panel_title_->setText(!link->label.isEmpty()       ? link->label
                          : link->no_clear_connection ? QStringLiteral("No clear connection found")
                                                      : QStringLiteral("No label yet"));

    QStringList meta;
    if (link->kind == FamilyLinkKind::Inferred) {
        meta << QStringLiteral("No citation found: this link is inferred.");
    } else if (link->from_index) {
        meta << QStringLiteral("%1 cites %2, according to OpenAlex.")
                    .arg(paper_name(link->later), paper_name(link->earlier));
    } else {
        meta << QStringLiteral("%1 cites %2.")
                    .arg(paper_name(link->later), paper_name(link->earlier));
    }
    if (family_label_from_abstract(*graph_, *link)) {
        meta << (by_model ? QStringLiteral("Judged from abstracts only, so less certain.")
                          : QStringLiteral("This label comes from the abstract only."));
    }
    panel_meta_->setText(meta.join(QLatin1Char('\n')));

    QStringList body_parts;
    if (!link->summary.isEmpty()) {
        body_parts << link->summary;
    }
    const bool has_passage = !link->passage.isEmpty();
    if (has_passage) {
        body_parts << QStringLiteral("\u201c%1\u201d").arg(link->passage);
    } else if (body_parts.isEmpty() && link->passage_note.isEmpty() && !by_model) {
        body_parts << QStringLiteral("No passage saved for this link.");
    }
    panel_body_->setText(body_parts.join(QStringLiteral("\n\n")));
    panel_body_->setVisible(!body_parts.isEmpty());
    QStringList note;
    if (has_passage) {
        note << (link->passage_from.isEmpty()
                     ? QStringLiteral("Passage from an abstract")
                     : QStringLiteral("Passage from: %1").arg(paper_name(link->passage_from)));
    }
    if (by_model) {
        const QDateTime answered = QDateTime::fromString(link->answered_at, Qt::ISODate);
        note << QStringLiteral("%1 by a model: %2 through %3, %4")
                    .arg(link->label.isEmpty() ? QStringLiteral("Judged")
                                               : QStringLiteral("Label written"),
                         link->model, link->provider,
                         answered.toLocalTime().date().toString(QStringLiteral("d MMM yyyy")));
    }
    if (!link->passage_note.isEmpty()) {
        note << link->passage_note;
    }
    panel_note_->setText(note.join(QLatin1Char('\n')));
    panel_note_->setVisible(!note.isEmpty());
    show_details_bar();

    refresh_link_actions();
}

void FamilyTreeTab::setup_labelling(QFrame* toolbar) {
    label_btn_ = new QToolButton(toolbar);
    label_btn_->setObjectName(QStringLiteral("familyLabelButton"));
    label_btn_->setAutoRaise(true);
    connect(label_btn_, &QToolButton::clicked, this, [this]() {
        if (job_) {
            stop_labelling(label_result_text(*job_));
        } else {
            start_labelling(links_to_label());
        }
    });

    label_menu_btn_ = new QToolButton(toolbar);
    label_menu_btn_->setObjectName(QStringLiteral("familyLabelMenu"));
    label_menu_btn_->setText(QStringLiteral("\u22ef"));
    label_menu_btn_->setToolTip(QStringLiteral("Labels written by another model"));
    label_menu_btn_->setAutoRaise(true);
    label_menu_btn_->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(label_menu_btn_);
    relabel_action_ = menu->addAction(QString());
    label_menu_btn_->setMenu(menu);
    connect(relabel_action_, &QAction::triggered, this,
            [this]() { start_labelling(links_to_relabel()); });

    connect(text_finder_, &FamilyLabeller::answered, this, [this](const FamilyLabelAnswer& answer) {
        const auto index = static_cast<std::size_t>(answer.index);
        if (index < finding_.size()) {
            has_text_.insert(finding_[index], answer.status == FamilyLabelAnswer::Status::Ready);
        }
    });
    const auto found = [this]() {
        for (const LinkId& id : std::exchange(finding_, {})) {
            if (!has_text_.contains(id)) {
                has_text_.insert(id, false);
            }
        }
        find_links_with_text();
        refresh_controls();
        show_link_panel();
    };
    connect(text_finder_, &FamilyLabeller::finished, this, found);
    connect(text_finder_, &FamilyLabeller::failed, this, [this](const QString& message, bool) {
        finding_.clear();
        find_error_ = message;
        refresh_controls();
    });

    connect(labeller_, &FamilyLabeller::answered, this, &FamilyTreeTab::take_answer);
    connect(labeller_, &FamilyLabeller::finished, this, [this]() {
        if (job_) {
            stop_labelling(label_result_text(*job_));
        }
    });
    connect(labeller_, &FamilyLabeller::failed, this, [this](const QString& message, bool needs_key) {
        stop_labelling(message);
        if (needs_key) {
            emit label_settings_requested(true);
        }
    });
}

void FamilyTreeTab::set_label_command_for_test(const QString& program,
                                               const QStringList& arguments) {
    text_finder_->set_command_for_test(program, arguments);
    labeller_->set_command_for_test(program, arguments);
}

void FamilyTreeTab::set_label_choice(const LinkLabelChoice& choice) {
    label_choice_ = choice;
    refresh_controls();
    show_link_panel();
}

bool FamilyTreeTab::has_hand_label(const LinkId& id) const {
    const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
    return link != nullptr && !link->label.isEmpty() && link->model.isEmpty();
}

std::vector<FamilyTreeTab::LinkId> FamilyTreeTab::links_to_label() const {
    std::vector<LinkId> links;
    for (const LinkId& id : shown_links_) {
        const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
        if (link != nullptr && link->label.isEmpty() && !link->no_clear_connection &&
            has_text_.value(id, false)) {
            links.push_back(id);
        }
    }
    return links;
}

std::vector<FamilyTreeTab::LinkId> FamilyTreeTab::links_to_relabel() const {
    std::vector<LinkId> links;
    if (!label_choice_.complete()) {
        return links;
    }
    const QString provider = link_label_provider_name(label_choice_.provider);
    for (const LinkId& id : shown_links_) {
        const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
        if (link != nullptr && !link->model.isEmpty() && has_text_.value(id, false) &&
            (link->model != label_choice_.model || link->provider != provider)) {
            links.push_back(id);
        }
    }
    return links;
}

void FamilyTreeTab::prepare_links(
    const std::vector<LinkId>& links,
    std::function<void(const std::vector<FamilyLinkEnds>&)> then) {
    std::vector<FamilyLinkEnds> ends;
    ends.reserve(links.size());
    for (const LinkId& id : links) {
        const FamilyPaper* earlier = graph_->paper(id.first);
        const FamilyPaper* later = graph_->paper(id.second);
        ends.push_back({earlier != nullptr ? *earlier : FamilyPaper{},
                        later != nullptr ? *later : FamilyPaper{}});
    }
    const QPointer<FamilyTreeTab> self(this);
    worker_pool_->start([path = db_path_, ends = std::move(ends), then = std::move(then),
                         self]() mutable {
        const auto db = Database::open_readonly_lightweight(
            path, Database::SchemaCaps{.has_references_graph = true});
        for (FamilyLinkEnds& link : ends) {
            for (FamilyPaper* paper : {&link.earlier, &link.later}) {
                if (!db || paper->in_library || paper->reference_row.isEmpty()) {
                    continue;
                }
                const QString stored =
                    db->reference_abstract(paper->reference_row.toUtf8().toStdString());
                if (!stored.isEmpty()) {
                    paper->abstract_text = stored;
                }
            }
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, ends = std::move(ends), then = std::move(then)]() {
                if (!self.isNull()) {
                    then(ends);
                }
            },
            Qt::QueuedConnection);
    });
}

void FamilyTreeTab::find_links_with_text() {
    if (!finding_.empty() || !find_error_.isEmpty()) {
        return;
    }
    for (const LinkId& id : shown_links_) {
        if (!has_text_.contains(id) && !has_hand_label(id)) {
            finding_.push_back(id);
        }
    }
    if (finding_.empty()) {
        return;
    }
    prepare_links(finding_, [this, asked = finding_](const std::vector<FamilyLinkEnds>& ends) {
        // A reload may have started the search again.
        if (asked == finding_ && !text_finder_->is_running()) {
            text_finder_->check(db_path_, ends);
        }
    });
}

void FamilyTreeTab::start_labelling(std::vector<LinkId> links) {
    if (job_ || links.empty() || !graph_) {
        return;
    }
    if (!label_choice_.complete()) {
        emit label_settings_requested(false);
        return;
    }
    label_note_.clear();
    job_ = LabelJob{.links = std::move(links), .choice = label_choice_};
    const std::uint64_t id = ++job_id_;
    mark_writing();
    refresh_controls();
    show_link_panel();
    prepare_links(job_->links, [this, id](const std::vector<FamilyLinkEnds>& ends) {
        if (job_ && id == job_id_) {
            labeller_->label(db_path_, ends, job_->choice);
        }
    });
}

void FamilyTreeTab::stop_labelling(const QString& message) {
    labeller_->cancel();
    job_.reset();
    label_note_ = message;
    mark_writing();
    refresh_controls();
    show_link_panel();
}

void FamilyTreeTab::mark_writing() {
    const LinkId now = job_ && job_->done < job_->links.size() ? job_->links[job_->done] : LinkId();
    canvas_->set_writing(now.first, now.second);
}

void FamilyTreeTab::change_graph(const std::function<void(FamilyGraph&)>& change) {
    auto changed = std::make_shared<FamilyGraph>(*graph_);
    change(*changed);
    graph_ = std::move(changed);
    ++labels_version_;
    refresh_canvas();
    show_link_panel();
}

void FamilyTreeTab::take_answer(const FamilyLabelAnswer& answer) {
    using Status = FamilyLabelAnswer::Status;
    const auto index = static_cast<std::size_t>(answer.index);
    if (!job_ || index >= job_->links.size()) {
        return;
    }
    job_->done = index + 1;
    mark_writing();
    if (answer.status != Status::Labelled && answer.status != Status::NoClearConnection) {
        ++(answer.status == Status::Unusable ? job_->unusable
           : answer.status == Status::CutOff ? job_->cut_off
                                             : job_->without_text);
        refresh_controls();
        return;
    }
    FamilyModelLabel label;
    label.earlier = job_->links[index].first;
    label.later = job_->links[index].second;
    label.words = answer.status == Status::Labelled ? answer.words : QString();
    label.summary = answer.status == Status::Labelled ? answer.summary : QString();
    label.sentence = answer.sentence;
    label.from_text = answer.from_text;
    label.abstract_only = answer.abstract_only;
    label.provider = answer.provider;
    label.model = answer.model;
    label.answered_at = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    ++(label.words.isEmpty() ? job_->unclear : job_->labelled);

    const FamilyLink* link = graph_->link(label.earlier, label.later);
    const bool keeps_old = label.words.isEmpty() && link != nullptr && !link->label.isEmpty();
    if (link == nullptr || keeps_old || has_hand_label(job_->links[index])) {
        refresh_controls();
        return;
    }
    if (const auto saved = save_family_model_label(db_path_, *graph_, label); !saved) {
        stop_labelling(saved.error());
        return;
    }
    change_graph([&label](FamilyGraph& graph) { graph.set_model_label(label); });
}

void FamilyTreeTab::delete_label(const LinkId& id) {
    if (!graph_ || job_ || has_hand_label(id)) {
        return;
    }
    if (const auto removed = remove_family_model_label(db_path_, *graph_, id.first, id.second);
        !removed) {
        label_note_ = removed.error();
        refresh_controls();
        return;
    }
    label_note_.clear();
    change_graph([&id](FamilyGraph& graph) { graph.clear_model_label(id.first, id.second); });
}

QString FamilyTreeTab::label_result_text(const LabelJob& job) const {
    QStringList parts{QStringLiteral("%1 labelled").arg(job.labelled)};
    if (job.unclear > 0) {
        parts << QStringLiteral("%1 with no clear connection").arg(job.unclear);
    }
    if (job.cut_off > 0) {
        parts << QStringLiteral("%1 with a cut-off answer").arg(job.cut_off);
    }
    if (job.unusable > 0) {
        parts << QStringLiteral("%1 with an unusable answer").arg(job.unusable);
    }
    if (job.without_text > 0) {
        parts << QStringLiteral("%1 without text").arg(job.without_text);
    }
    return parts.join(QStringLiteral(", "));
}

void FamilyTreeTab::refresh_label_button() {
    const QString provider = link_label_provider_name(label_choice_.provider);
    const QString privacy =
        label_choice_.complete()
            ? QStringLiteral("Asks %1 through %2 to describe each connection in a few words. "
                             "Passages and abstracts of these papers are sent there.")
                  .arg(label_choice_.model, provider)
            : QStringLiteral("Asks a text model to describe each connection in a few words. "
                             "Passages and abstracts of these papers are sent to its provider. "
                             "You choose the model first.");
    const std::size_t relabel = links_to_relabel().size();
    label_menu_btn_->setVisible(!job_ && relabel > 0);
    relabel_action_->setText(
        QStringLiteral("Relabel %1 with %2").arg(relabel).arg(label_choice_.model));
    relabel_action_->setToolTip(privacy);

    if (job_) {
        label_btn_->setText(QStringLiteral("Stop (%1 of %2)")
                                .arg(std::min(job_->done + 1, job_->links.size()))
                                .arg(job_->links.size()));
        label_btn_->setToolTip(QStringLiteral("Labels already written are kept."));
        label_btn_->setEnabled(true);
        return;
    }
    const std::size_t count = links_to_label().size();
    label_btn_->setEnabled(count > 0);
    label_btn_->setToolTip(privacy);
    if (count > 0) {
        label_btn_->setText(count == 1 ? QStringLiteral("Label 1 connection")
                                       : QStringLiteral("Label %1 connections").arg(count));
        return;
    }
    if (!find_error_.isEmpty() || !finding_.empty() || shown_links_.empty()) {
        label_btn_->setText(QStringLiteral("Label connections"));
        label_btn_->setToolTip(!find_error_.isEmpty() ? find_error_
                               : !finding_.empty()
                                   ? QStringLiteral("Looking for text to label from...")
                                   : QStringLiteral("There are no connections on screen."));
        return;
    }
    const auto without_label = std::count_if(
        shown_links_.begin(), shown_links_.end(), [this](const LinkId& id) {
            const FamilyLink* link = graph_ ? graph_->link(id.first, id.second) : nullptr;
            return link != nullptr && link->label.isEmpty() && !link->no_clear_connection;
        });
    label_btn_->setText(without_label > 0 ? QStringLiteral("No text to label from")
                                          : QStringLiteral("All labelled"));
    label_btn_->setToolTip(
        without_label > 0
            ? QStringLiteral("Mouse has no passage and no two abstracts for the connections "
                             "without a label, or they are not between papers.")
            : QStringLiteral("Every connection on screen has a label or was judged unclear."));
}

void FamilyTreeTab::search_online() {
    const FamilyPaper* p = graph_ ? graph_->paper(state_.root) : nullptr;
    if (p == nullptr) {
        return;
    }
    search_error_root_.clear();
    lookup_->start(*p);
    refresh_canvas();
}

const FamilyOutsideRecord* FamilyTreeTab::saved_lookup() const {
    const auto it = std::find_if(lookups_.begin(), lookups_.end(), [this](const auto& record) {
        return record.subject_id == state_.root;
    });
    return it == lookups_.end() ? nullptr : &*it;
}

void FamilyTreeTab::show_abstract(const QString& text) {
    const FamilyPaper* p = graph_ ? graph_->paper(selected_paper_) : nullptr;
    const QString none =
        p != nullptr && p->looked_up
            ? QStringLiteral("No abstract was found for this paper.")
            : (p != nullptr && p->doi.isEmpty()
                   ? QStringLiteral("Mouse has no details for this paper yet, only what the "
                                    "reference list says.")
                   : QStringLiteral("Mouse has no abstract for this paper yet."));
    panel_body_->setText(text.isEmpty() ? none : QStringLiteral("Abstract:\n") + text);
    panel_body_->show();
}

void FamilyTreeTab::read_stored_abstract(const FamilyPaper& paper) {
    const QPointer<FamilyTreeTab> self(this);
    worker_pool_->start([path = db_path_, id = paper.id, in_library = paper.in_library,
                         row = paper.reference_row, fallback = paper.abstract_text, self]() {
        QString text;
        if (in_library) {
            if (const auto db = Database::open_readonly_lightweight(path, Database::SchemaCaps{})) {
                text = db->document_abstract(id.toUtf8().toStdString());
            }
        } else if (const auto db = Database::open_readonly_lightweight(
                       path, Database::SchemaCaps{.has_references_graph = true})) {
            text = db->reference_abstract(row.toUtf8().toStdString());
        }
        if (text.isEmpty()) {
            text = fallback;
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, id, text]() {
                if (!self.isNull() && self->selected_paper_ == id) {
                    self->show_abstract(text);
                }
            },
            Qt::QueuedConnection);
    });
}

void FamilyTreeTab::apply_theme() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    back_btn_->setIcon(icon(IconId::ChevronLeft, t.text_secondary, 14));
    canvas_->update();
}

void FamilyTreeTab::apply_ui_font(const QFont& font) {
    setFont(font);
    QFont title = font;
    title.setPointSizeF(font.pointSizeF() + 1.0);
    title.setWeight(QFont::DemiBold);
    QFont small = font;
    small.setPointSizeF(std::max(6.0, font.pointSizeF() - 1.0));
    panel_title_->setFont(title);
    panel_kind_->setFont(small);
    panel_note_->setFont(small);
    canvas_->apply_ui_font(font);
}

}  // namespace mouse
