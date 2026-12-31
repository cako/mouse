#include "family_tree_widget.hpp"

#include "crossref.hpp"
#include "database.hpp"
#include "family_lookup.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QButtonGroup>
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace mouse {

namespace {

constexpr double kMargin = 28.0;
constexpr double kCardPadding = 10.0;
constexpr std::size_t kMaxHistory = 50;

[[nodiscard]] QString not_labelled_yet() {
    return QStringLiteral("not labelled yet");
}

/// Splits `text` into at most `max_lines` lines of `width`, eliding the last one.
[[nodiscard]] QStringList wrap_text(const QString& text,
                                    const QFont& font,
                                    double width,
                                    int max_lines) {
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

[[nodiscard]] QPainterPath arrow_head(const QPointF& tip, double size) {
    QPainterPath head;
    head.moveTo(tip);
    head.lineTo(tip.x() - size, tip.y() - size * 0.55);
    head.lineTo(tip.x() - size, tip.y() + size * 0.55);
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
                                   FamilyTree tree,
                                   FamilyTreeView::Visible visible,
                                   const QString& empty_message) {
    graph_ = std::move(graph);
    tree_ = std::move(tree);
    visible_ = std::move(visible);
    empty_message_ = empty_message;
    message_.clear();
    rebuild_layout();
    update();
}

void FamilyTreeCanvas::set_message(const QString& message) {
    message_ = message;
    update();
}

void FamilyTreeCanvas::set_selected_paper(const QString& id) {
    selected_paper_ = id;
    selected_earlier_.clear();
    selected_later_.clear();
    update();
}

void FamilyTreeCanvas::set_selected_link(const QString& earlier, const QString& later) {
    selected_paper_.clear();
    selected_earlier_ = earlier;
    selected_later_ = later;
    update();
}

void FamilyTreeCanvas::rebuild_layout() {
    cards_.clear();
    buttons_.clear();
    arrows_.clear();
    hovered_arrow_ = -1;
    empty_message_rect_ = {};
    if (!graph_ || visible_.generations.empty()) {
        return;
    }

    const bool forward = tree_.direction() == FamilyDirection::Descendants;
    const QFontMetricsF title_fm(title_font_);
    const QFontMetricsF byline_fm(byline_font_);
    const QFontMetricsF small_fm(small_font_);
    const double em = title_fm.height();
    const double card_w = em * 14.5;
    const double base_h = 2.0 * kCardPadding + byline_fm.height() + 2.0 * title_fm.height() + 4.0;
    const double outside_h = base_h + small_fm.height() + 2.0;
    const double row_gap = em * 1.5;
    const double button_d = em * 1.7;
    const double column_gap = em * 14.0;

    // Generation k sits k columns away from the root, to the right or to the left of it.
    const auto column_x = [&](int generation) {
        return (forward ? 1.0 : -1.0) * generation * (card_w + column_gap);
    };

    double anchor_y = 0.0;
    for (std::size_t g = 0; g < visible_.generations.size(); ++g) {
        const auto& column = visible_.generations[g];
        const int generation = static_cast<int>(g);
        const auto more = std::find_if(visible_.more.begin(), visible_.more.end(),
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
            card.generation = generation;
            card.outside = !p->in_library;
            card.is_root = generation == 0;
            card.rect = QRectF(x, y, card_w, card.outside ? outside_h : base_h);
            card.full_title = p->title;
            card.byline = byline_fm.elidedText(family_byline(*p), Qt::ElideRight,
                                               card_w - 2.0 * kCardPadding);
            card.title_lines = wrap_text(p->title, title_font_, card_w - 2.0 * kCardPadding, 2);

            if (node.branch_count > 0) {
                Button button;
                button.id = node.id;
                button.kind = node.is_open ? ButtonKind::Close : ButtonKind::Open;
                button.text = node.is_open ? QStringLiteral("\u2212")
                                           : QStringLiteral("+%1").arg(node.branch_count);
                const QString what =
                    forward ? QStringLiteral("descendants") : QStringLiteral("ancestors");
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
            cards_.push_back(std::move(card));
        }
        if (more != visible_.more.end()) {
            Button button;
            button.id = more->id;
            button.kind = ButtonKind::More;
            button.text = QStringLiteral("+%1").arg(more->remaining);
            button.tooltip = QStringLiteral("Show more of this generation (%1 left)").arg(more->remaining);
            const double bw = std::max(
                button_d, QFontMetricsF(button_font_).horizontalAdvance(button.text) + em * 0.8);
            button.rect = QRectF(x + 0.5 * (card_w - bw), y - 0.5 * row_gap, bw, button_d);
            buttons_.push_back(std::move(button));
        }
        anchor_y = next_anchor;
    }

    if (visible_.generations.size() == 1 && !empty_message_.isEmpty() && !cards_.empty() &&
        buttons_.empty()) {
        const QRectF root = cards_.front().rect;
        const double w = card_w * 1.2;
        const double left = forward ? root.right() + em * 1.5 : root.left() - em * 1.5 - w;
        empty_message_rect_ = QRectF(left, root.top() - em, w, root.height() + 2.0 * em);
    }

    // Shift everything so the content starts at the margin.
    QRectF bounds = empty_message_rect_;
    for (const Card& card : cards_) {
        bounds = bounds.united(card.rect);
    }
    for (const Button& button : buttons_) {
        bounds = bounds.united(button.rect);
    }
    const QPointF shift(kMargin - bounds.left(), kMargin - bounds.top());
    for (Card& card : cards_) {
        card.rect.translate(shift);
    }
    for (Button& button : buttons_) {
        button.rect.translate(shift);
    }
    if (!empty_message_rect_.isNull()) {
        empty_message_rect_.translate(shift);
    }
    rebuild_arrows();

    setMinimumSize(QSizeF(bounds.width() + 2.0 * kMargin, bounds.height() + 2.0 * kMargin)
                       .toSize());
    update_offset();
}

void FamilyTreeCanvas::rebuild_arrows() {
    const bool forward = tree_.direction() == FamilyDirection::Descendants;
    const QFontMetricsF small_fm(small_font_);
    const double em = QFontMetricsF(title_font_).height();
    const double head = em * 0.55;
    const double bend = em * 3.0;

    for (const FamilyTreeView::Edge& edge : visible_.edges) {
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
        arrow.abstract_only =
            arrow.labelled && (link->abstract_only || earlier->outside || later->outside);

        if (edge.main) {
            const QString& near_id = forward ? edge.earlier : edge.later;
            const Card& far_card = forward ? *later : *earlier;
            const QRectF hub = button_rect(near_id, ButtonKind::Close).translated(-offset_);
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
                arrow.head = arrow_head(tip, head);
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
                arrow.head = arrow_head(tip, head);
                label_left = start.x();
                label_right = knee.x();
            }
            arrow.text = arrow.labelled ? link->label : not_labelled_yet();
            const double w = label_right - label_left - em * 0.6;
            arrow.text_lines = wrap_text(arrow.text, arrow.labelled ? small_font_ : small_italic_font_,
                                         w, 2);
            const double h = small_fm.height() * static_cast<double>(arrow.text_lines.size());
            arrow.text_rect = QRectF(label_left + em * 0.3, y - h - 4.0, w, h);
        } else {
            // Faint links leave from the lower part of the cards, clear of the labels.
            const double drop = em * 1.2;
            if (earlier->generation == later->generation) {
                const double side = forward ? earlier->rect.right() : earlier->rect.left();
                const double out = side + (forward ? 1.0 : -1.0) * em * 3.2;
                const QPointF a(side, earlier->rect.center().y() + drop);
                const QPointF b(side, later->rect.center().y() + drop);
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

void FamilyTreeCanvas::update_offset() {
    offset_ = QPointF(std::max(0.0, std::floor(0.5 * (width() - minimumWidth()))),
                      std::max(0.0, std::floor(0.5 * (height() - minimumHeight()))));
}

const FamilyTreeCanvas::Card* FamilyTreeCanvas::find_card(const QString& id) const {
    const auto it =
        std::find_if(cards_.begin(), cards_.end(), [&](const Card& c) { return c.id == id; });
    return it == cards_.end() ? nullptr : &*it;
}

QRectF FamilyTreeCanvas::card_rect(const QString& id) const {
    const Card* card = find_card(id);
    return card == nullptr ? QRectF() : card->rect.translated(offset_);
}

QRectF FamilyTreeCanvas::button_rect(const QString& id, ButtonKind kind) const {
    for (const Button& button : buttons_) {
        if (button.id == id && button.kind == kind) {
            return button.rect.translated(offset_);
        }
    }
    return {};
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
            return arrow.path.pointAtPercent(0.5) + offset_;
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
    return rect.translated(offset_);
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
        const QPointF pos = QPointF(help->pos()) - offset_;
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
    update_offset();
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
    p.translate(offset_);

    const auto is_selected = [this](const Arrow& a) {
        return a.earlier == selected_earlier_ && a.later == selected_later_;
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
    for (std::size_t i = 0; i < arrows_.size(); ++i) {
        const Arrow& arrow = arrows_[i];
        if (!arrow.main) {
            continue;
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
            line.moveTop(arrow.text_rect.bottom() + 8.0);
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
        const bool open = button.kind == ButtonKind::Close;
        p.setPen(QPen(open ? t.border_strong : t.accent_border, 1.0));
        p.setBrush(open ? t.bg_elevated : t.accent_subtle);
        p.drawRoundedRect(button.rect, 0.5 * button.rect.height(), 0.5 * button.rect.height());
        p.setPen(open ? t.text_secondary : t.accent);
        p.drawText(button.rect, Qt::AlignCenter, button.text);
    }

    if (!empty_message_rect_.isNull()) {
        p.setFont(title_font_);
        p.setPen(t.text_muted);
        p.drawText(empty_message_rect_, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap,
                   empty_message_);
    }
}

void FamilyTreeCanvas::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    pressed_ = true;
    panning_ = false;
    press_pos_ = event->position();
    last_global_pos_ = event->globalPosition().toPoint();
    event->accept();
}

void FamilyTreeCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (pressed_) {
        const QPoint global = event->globalPosition().toPoint();
        if (!panning_ && (event->position() - press_pos_).manhattanLength() > 6.0) {
            panning_ = true;
            setCursor(Qt::ClosedHandCursor);
        }
        if (panning_) {
            const QPoint delta = global - last_global_pos_;
            last_global_pos_ = global;
            emit pan_requested(delta);
        }
        event->accept();
        return;
    }
    const QPointF pos = event->position() - offset_;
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
    if (event->button() != Qt::LeftButton || !pressed_) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    pressed_ = false;
    unsetCursor();
    event->accept();
    if (std::exchange(panning_, false)) {
        return;
    }
    // Copy what was hit before emitting: the receiver may replace the whole layout.
    const QPointF pos = event->position() - offset_;
    if (const int b = button_at(pos); b >= 0) {
        const Button hit = buttons_[static_cast<std::size_t>(b)];
        switch (hit.kind) {
            case ButtonKind::Open: emit open_requested(hit.id); break;
            case ButtonKind::Close: emit close_requested(hit.id); break;
            case ButtonKind::More: emit more_requested(hit.id); break;
        }
    } else if (const int c = card_at(pos); c >= 0) {
        const QString id = cards_[static_cast<std::size_t>(c)].id;
        emit paper_clicked(id);
    } else if (const int a = arrow_at(pos); a >= 0) {
        const QString earlier = arrows_[static_cast<std::size_t>(a)].earlier;
        const QString later = arrows_[static_cast<std::size_t>(a)].later;
        emit link_clicked(earlier, later);
    }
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
    setup_ui();
    apply_theme();
    refresh_controls();
    reload();
}

FamilyTreeTab::~FamilyTreeTab() {
    load_generation_->fetch_add(1);
    lookup_->cancel();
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
    ancestors_btn_ = make_button(QStringLiteral("Ancestors"),
                                 QStringLiteral("Earlier papers this one builds on"), true);
    descendants_btn_ = make_button(QStringLiteral("Descendants"),
                                   QStringLiteral("Later papers that build on this one"), true);
    auto* directions = new QButtonGroup(this);
    directions->setExclusive(true);
    directions->addButton(ancestors_btn_);
    directions->addButton(descendants_btn_);
    outside_btn_ = make_button(QStringLiteral("Outside papers"),
                               QStringLiteral("Show papers that are not in your library"), true);
    look_btn_ = make_button(QStringLiteral("Look outside"), {}, false);

    status_label_ = new QLabel(toolbar);
    status_label_->setObjectName(QStringLiteral("topicMapStatus"));
    status_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    status_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    bar->addWidget(back_btn_);
    bar->addSpacing(4);
    bar->addWidget(ancestors_btn_);
    bar->addWidget(descendants_btn_);
    bar->addSpacing(4);
    bar->addWidget(look_btn_);
    bar->addWidget(outside_btn_);
    bar->addWidget(status_label_, 1);

    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setChildrenCollapsible(false);
    scroll_ = new QScrollArea(splitter_);
    scroll_->setObjectName(QStringLiteral("familyTreeScroll"));
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    canvas_ = new FamilyTreeCanvas(scroll_);
    scroll_->setWidget(canvas_);

    auto* panel_scroll = new QScrollArea(splitter_);
    panel_scroll->setObjectName(QStringLiteral("familyTreePanel"));
    panel_scroll->setFrameShape(QFrame::NoFrame);
    panel_scroll->setWidgetResizable(true);
    panel_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    panel_scroll->setMinimumWidth(240);
    auto* panel = new QWidget(panel_scroll);
    auto* side = new QVBoxLayout(panel);
    side->setContentsMargins(16, 16, 16, 16);
    side->setSpacing(10);
    const auto make_label = [panel, side](const char* name, bool selectable) {
        auto* label = new QLabel(panel);
        label->setObjectName(QString::fromLatin1(name));
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        if (selectable) {
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        }
        side->addWidget(label);
        return label;
    };
    panel_kind_ = make_label("familyPanelKind", false);
    panel_title_ = make_label("familyPanelTitle", true);
    panel_meta_ = make_label("familyPanelMeta", true);
    panel_body_ = make_label("familyPanelBody", true);
    panel_note_ = make_label("familyPanelNote", true);
    const auto make_action = [panel, side](const QString& text) {
        auto* button = new QPushButton(text, panel);
        button->setObjectName(QStringLiteral("secondaryButton"));
        side->addWidget(button);
        return button;
    };
    see_ancestors_btn_ = make_action(QStringLiteral("See ancestors"));
    see_descendants_btn_ = make_action(QStringLiteral("See descendants"));
    open_btn_ = make_action(QStringLiteral("Open paper"));
    reveal_btn_ = make_action(QStringLiteral("Show in Library"));
    web_btn_ = make_action(QStringLiteral("Open web page"));
    side->addStretch(1);
    legend_ = make_label("familyPanelLegend", false);
    legend_->setText(QStringLiteral(
        "Solid arrow: the later paper cites the earlier one.\n"
        "Dashed arrow: no citation found, the link is inferred.\n"
        "Faint line: another link between papers shown here.\n"
        "Hollow box: not in your library."));
    panel_scroll->setWidget(panel);

    splitter_->addWidget(scroll_);
    splitter_->addWidget(panel_scroll);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 0);
    splitter_->setSizes({900, 310});

    root_layout->addWidget(toolbar);
    root_layout->addWidget(splitter_, 1);

    connect(back_btn_, &QToolButton::clicked, this, &FamilyTreeTab::go_back);
    connect(ancestors_btn_, &QToolButton::clicked, this,
            [this]() { navigate_to(state_.root, FamilyDirection::Ancestors); });
    connect(descendants_btn_, &QToolButton::clicked, this,
            [this]() { navigate_to(state_.root, FamilyDirection::Descendants); });
    connect(outside_btn_, &QToolButton::toggled, this, [this](bool on) {
        show_outside_ = on;
        rebuild_tree(false);
    });
    connect(look_btn_, &QToolButton::clicked, this, [this]() {
        if (lookup_->is_running()) {
            lookup_->cancel();
            refresh_controls();
        } else {
            look_outside();
        }
    });

    connect(canvas_, &FamilyTreeCanvas::paper_clicked, this, &FamilyTreeTab::select_paper);
    connect(canvas_, &FamilyTreeCanvas::link_clicked, this, &FamilyTreeTab::select_link);
    connect(canvas_, &FamilyTreeCanvas::open_requested, this, [this](const QString& id) {
        state_.view.open(tree_, id);
        refresh_canvas();
        scroll_to_generation(
            static_cast<int>(state_.view.visible(*graph_, tree_).generations.size()) - 1);
    });
    connect(canvas_, &FamilyTreeCanvas::close_requested, this, [this](const QString& id) {
        state_.view.close(id);
        refresh_canvas();
    });
    connect(canvas_, &FamilyTreeCanvas::more_requested, this, [this](const QString& id) {
        state_.view.show_more(id);
        refresh_canvas();
    });
    connect(canvas_, &FamilyTreeCanvas::pan_requested, this, [this](const QPoint& delta) {
        scroll_->horizontalScrollBar()->setValue(scroll_->horizontalScrollBar()->value() -
                                                 delta.x());
        scroll_->verticalScrollBar()->setValue(scroll_->verticalScrollBar()->value() - delta.y());
    });

    connect(see_ancestors_btn_, &QPushButton::clicked, this,
            [this]() { navigate_to(selected_paper_, FamilyDirection::Ancestors); });
    connect(see_descendants_btn_, &QPushButton::clicked, this,
            [this]() { navigate_to(selected_paper_, FamilyDirection::Descendants); });
    connect(open_btn_, &QPushButton::clicked, this,
            [this]() { emit paper_open_requested(selected_paper_); });
    connect(reveal_btn_, &QPushButton::clicked, this,
            [this]() { emit paper_reveal_in_library_requested(selected_paper_); });
    connect(web_btn_, &QPushButton::clicked, this, [this]() {
        const FamilyPaper* p = graph_ ? graph_->paper(selected_paper_) : nullptr;
        if (p != nullptr && !p->doi.isEmpty()) {
            emit web_page_requested(QUrl(QStringLiteral("https://doi.org/") + p->doi));
        }
    });

    connect(lookup_, &FamilyLookup::progress, status_label_, &QLabel::setText);
    connect(lookup_, &FamilyLookup::failed, this, [this](const QString& message) {
        refresh_controls();
        status_label_->setText(message);
    });
    connect(lookup_, &FamilyLookup::finished, this, [this](const FamilyOutsideRecord& record) {
        FamilyOutsideRecord merged = record;
        if (const FamilyOutsideRecord* before = current_lookup();
            before != nullptr && before->subject_id == record.subject_id && !record.tried.isEmpty()) {
            // Title lookups come in batches; keep the earlier ones.
            merged.papers.insert(merged.papers.begin(), before->papers.begin(), before->papers.end());
            merged.tried = before->tried + merged.tried;
        }
        if (save_family_outside(db_path_, merged)) {
            show_outside_ = true;
            view_is_stale_ = true;
            reload();
        } else {
            refresh_controls();
            status_label_->setText(QStringLiteral("Could not save what OpenAlex returned."));
        }
    });
}

void FamilyTreeTab::reload() {
    const std::uint64_t generation = load_generation_->fetch_add(1) + 1;
    if (!graph_) {
        canvas_->set_message(QStringLiteral("Reading the citations in your library..."));
    }
    const QPointer<FamilyTreeTab> self(this);
    worker_pool_->start([path = db_path_, generation, latest = load_generation_, self]() {
        if (latest->load() != generation) {
            return;
        }
        Loaded loaded;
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
    rebuild_tree(!first && !std::exchange(view_is_stale_, false));
    select_paper(selected_paper_.isEmpty() ? state_.root : selected_paper_);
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
    tree_ = FamilyTree::build(*graph_, state_.root, state_.direction, show_outside_);
    if (!keep_view) {
        state_.view.reset(tree_);
    }
    refresh_canvas();
    scroll_to_generation(0);
    emit title_changed(QStringLiteral("Family: %1").arg(paper_name(state_.root)));
}

void FamilyTreeTab::refresh_canvas() {
    const bool forward = state_.direction == FamilyDirection::Descendants;
    QString empty = forward ? QStringLiteral("Mouse knows no later paper that builds on this one.")
                            : QStringLiteral("Mouse knows no earlier paper behind this one.");
    if (!show_outside_ && !graph_->step(state_.root, state_.direction).isEmpty()) {
        empty = QStringLiteral("Nothing in your library. Press \"Outside papers\" to see the others.");
    } else if (current_lookup() == nullptr) {
        empty += QStringLiteral("\n\nPress \"Look outside\" to ask OpenAlex.");
    }
    canvas_->set_content(graph_, tree_, state_.view.visible(*graph_, tree_), empty);
    refresh_controls();
}

void FamilyTreeTab::scroll_to_generation(int generation) {
    // The scroll area learns the canvas's new size on the next event-loop pass.
    QTimer::singleShot(0, this, [this, generation]() {
        const QRectF rect = canvas_->generation_rect(generation);
        if (!rect.isNull()) {
            scroll_->ensureVisible(static_cast<int>(rect.center().x()),
                                   static_cast<int>(rect.center().y()),
                                   static_cast<int>(0.5 * rect.width()) + 40,
                                   static_cast<int>(0.5 * rect.height()) + 40);
        }
    });
}

void FamilyTreeTab::refresh_controls() {
    const bool forward = state_.direction == FamilyDirection::Descendants;
    ancestors_btn_->setChecked(!forward);
    descendants_btn_->setChecked(forward);
    back_btn_->setEnabled(!history_.empty());

    const FamilyOutsideRecord* looked = current_lookup();
    const bool running = lookup_->is_running();
    look_btn_->setEnabled(graph_ != nullptr);
    look_btn_->setText(running ? QStringLiteral("Stop looking")
                               : (looked != nullptr ? QStringLiteral("Look again")
                                         : QStringLiteral("Look outside")));
    look_btn_->setToolTip(
        (forward ? QStringLiteral("Ask OpenAlex which papers cite this one.")
                 : QStringLiteral("Ask OpenAlex about references Mouse knows too little about.")) +
        QStringLiteral("\nSends only titles, DOIs and OpenAlex IDs.") +
        (looked != nullptr ? QStringLiteral("\nLast asked: %1").arg(looked->fetched_at.left(10))
                           : QString()));
    {
        const QSignalBlocker blocker(outside_btn_);
        outside_btn_->setChecked(show_outside_);
    }
    if (!running) {
        status_label_->setText(graph_ ? summary_text() : QString());
    }
}

QString FamilyTreeTab::summary_text() const {
    if (!warning_.isEmpty()) {
        return warning_;
    }
    const bool forward = state_.direction == FamilyDirection::Descendants;
    QString text = QStringLiteral("%1 %2").arg(tree_.size() - 1).arg(
        forward ? QStringLiteral("descendants") : QStringLiteral("ancestors"));
    if (const FamilyOutsideRecord* looked = current_lookup();
        show_outside_ && looked != nullptr && forward &&
        looked->total > static_cast<int>(looked->papers.size())) {
        text += QStringLiteral(". OpenAlex counts %1 citing papers; the %2 most cited are here")
                    .arg(looked->total)
                    .arg(looked->papers.size());
    }
    return text;
}

void FamilyTreeTab::show_paper(const QString& doc_id, FamilyDirection direction) {
    navigate_to(doc_id, direction);
}

void FamilyTreeTab::navigate_to(const QString& id, FamilyDirection direction) {
    if (id.isEmpty() || (id == state_.root && direction == state_.direction)) {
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
    state_.direction = direction;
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
    canvas_->set_selected_paper(id);
    show_paper_panel();
}

void FamilyTreeTab::select_link(const QString& earlier, const QString& later) {
    selected_paper_.clear();
    selected_earlier_ = earlier;
    selected_later_ = later;
    canvas_->set_selected_link(earlier, later);
    show_link_panel();
}

void FamilyTreeTab::show_paper_panel() {
    const FamilyPaper* p = graph_ ? graph_->paper(selected_paper_) : nullptr;
    const bool known = p != nullptr;
    const bool in_library = known && p->in_library;
    panel_kind_->setText(!known ? QString()
                                : (in_library ? QStringLiteral("In your library")
                                              : QStringLiteral("Not in your library")));
    panel_title_->setText(known ? p->title : QString());
    panel_meta_->setText(known ? family_byline(*p) : QString());

    panel_body_->hide();
    if (known && !in_library) {
        if (p->reference_row.isEmpty()) {
            show_abstract(p->abstract_text);
        } else {
            read_stored_abstract(*p);
        }
    }
    panel_note_->hide();
    see_ancestors_btn_->setVisible(known);
    see_descendants_btn_->setVisible(known);
    open_btn_->setVisible(in_library);
    reveal_btn_->setVisible(in_library);
    web_btn_->setVisible(known && !in_library && !p->doi.isEmpty());
}

void FamilyTreeTab::show_link_panel() {
    const FamilyLink* link = graph_ ? graph_->link(selected_earlier_, selected_later_) : nullptr;
    if (link == nullptr) {
        return;
    }
    const FamilyPaper* earlier = graph_->paper(link->earlier);
    const FamilyPaper* later = graph_->paper(link->later);
    const bool outside = (earlier != nullptr && !earlier->in_library) ||
                         (later != nullptr && !later->in_library);

    panel_kind_->setText(QStringLiteral("%1 \u2192 %2")
                             .arg(paper_name(link->earlier), paper_name(link->later)));
    panel_title_->setText(link->label.isEmpty() ? QStringLiteral("Not labelled yet") : link->label);

    QStringList meta;
    if (link->kind == FamilyLinkKind::Inferred) {
        meta << QStringLiteral("No citation found: this link is inferred.");
    } else if (link->from_index) {
        meta << QStringLiteral("The later paper cites the earlier one, according to OpenAlex.");
    } else {
        meta << QStringLiteral("The later paper cites the earlier one.");
    }
    if (!link->label.isEmpty() && (outside || link->abstract_only)) {
        meta << QStringLiteral("This label comes from the abstract only.");
    }
    panel_meta_->setText(meta.join(QLatin1Char('\n')));

    const bool has_passage = !link->passage.isEmpty();
    panel_body_->setText(has_passage ? QStringLiteral("\u201c%1\u201d").arg(link->passage)
                                     : QStringLiteral("No passage saved for this link."));
    panel_body_->setVisible(has_passage || link->passage_note.isEmpty());
    QStringList note;
    if (has_passage) {
        note << QStringLiteral("Passage from: %1").arg(paper_name(link->passage_from));
    }
    if (!link->passage_note.isEmpty()) {
        note << link->passage_note;
    }
    panel_note_->setText(note.join(QLatin1Char('\n')));
    panel_note_->setVisible(!note.isEmpty());
    for (QPushButton* button :
         {see_ancestors_btn_, see_descendants_btn_, open_btn_, reveal_btn_, web_btn_}) {
        button->hide();
    }
}

void FamilyTreeTab::look_outside() {
    const FamilyPaper* p = graph_ ? graph_->paper(state_.root) : nullptr;
    if (p == nullptr) {
        return;
    }
    if (state_.direction == FamilyDirection::Descendants || !graph_->has_stored_references(p->id)) {
        lookup_->start(*p, state_.direction);
        refresh_controls();
        return;
    }

    // Mouse fills in abstracts for references with a DOI by itself. That leaves the others.
    const FamilyOutsideRecord* before = current_lookup();
    std::vector<FamilyPaper> unknown;
    for (const QString& id : graph_->step(p->id, FamilyDirection::Ancestors)) {
        const FamilyPaper* reference = graph_->paper(id);
        if (!reference->in_library && reference->doi.isEmpty() &&
            !reference->looked_up && reference->abstract_text.isEmpty() &&
            (before == nullptr || !before->tried.contains(id))) {
            unknown.push_back(*reference);
        }
    }
    if (unknown.empty()) {
        status_label_->setText(QStringLiteral("Nothing left to ask OpenAlex about these references."));
        return;
    }
    lookup_->start_titles(p->id, std::move(unknown));
    refresh_controls();
}

const FamilyOutsideRecord* FamilyTreeTab::current_lookup() const {
    const auto it = std::find_if(lookups_.begin(), lookups_.end(), [this](const auto& record) {
        return record.subject_id == state_.root && record.direction == state_.direction;
    });
    return it == lookups_.end() ? nullptr : &*it;
}

void FamilyTreeTab::show_abstract(const QString& text) {
    const FamilyPaper* p = graph_ ? graph_->paper(selected_paper_) : nullptr;
    const QString none = p != nullptr && p->looked_up
                             ? QStringLiteral("No abstract was found for this paper.")
                             : QStringLiteral("Mouse has no abstract for this paper yet.");
    panel_body_->setText(text.isEmpty() ? none : QStringLiteral("Abstract:\n") + text);
    panel_body_->show();
}

void FamilyTreeTab::read_stored_abstract(const FamilyPaper& paper) {
    const QPointer<FamilyTreeTab> self(this);
    worker_pool_->start([path = db_path_, id = paper.id, row = paper.reference_row,
                         fallback = paper.abstract_text, self]() {
        QString text;
        if (const auto db = Database::open_readonly_lightweight(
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
    title.setPointSizeF(font.pointSizeF() + 2.0);
    title.setWeight(QFont::DemiBold);
    QFont small = font;
    small.setPointSizeF(std::max(6.0, font.pointSizeF() - 1.0));
    panel_title_->setFont(title);
    panel_kind_->setFont(small);
    panel_note_->setFont(small);
    legend_->setFont(small);
    canvas_->apply_ui_font(font);
}

}  // namespace mouse
