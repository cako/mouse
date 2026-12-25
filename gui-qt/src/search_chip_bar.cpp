#include "search_chip_bar.hpp"

#include "icons.hpp"
#include "theme.hpp"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QSize>
#include <QToolButton>
#include <algorithm>

namespace mouse {

namespace {

[[nodiscard]] QString elide_chip_value(const std::string& raw) {
    QString q = QString::fromUtf8(raw.data(), static_cast<int>(raw.size())).simplified();
    if (q.size() > 36) {
        q = q.left(35) + QChar(0x2026);
    }
    return q;
}

}  // namespace

SearchChipBar::SearchChipBar(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("searchChipBar"));
    layout_ = new QHBoxLayout(this);
    layout_->setContentsMargins(0, 2, 0, 2);
    layout_->setSpacing(6);
    chip_font_ = font();
    setVisible(false);
}

void SearchChipBar::set_state(const std::vector<FilterChip>& chips,
                              const std::vector<std::string>& warnings) {
    chips_ = chips;
    warnings_ = warnings;
    rebuild();
}

void SearchChipBar::apply_font(const QFont& font) {
    chip_font_ = font;
    if (font.pointSizeF() > 0.0) {
        chip_font_.setPointSizeF(std::max(7.5, font.pointSizeF() - 1.0));
    }
    setFont(chip_font_);
    rebuild();
}

void SearchChipBar::refresh_theme_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    for (QFrame* frame : findChildren<QFrame*>(QStringLiteral("filterChip"))) {
        const bool negated = frame->property("negated").toBool();
        const QColor icon_color = negated ? t.status_danger : t.text_secondary;
        for (QToolButton* btn : frame->findChildren<QToolButton*>(QStringLiteral("filterChipClose"))) {
            btn->setIcon(icon(IconId::Close, icon_color, 11));
        }
    }
}

void SearchChipBar::rebuild() {
    while (QLayoutItem* item = layout_->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }

    if (chips_.empty() && warnings_.empty()) {
        setVisible(false);
        return;
    }

    const ThemeTokens& t = ThemeManager::instance().tokens();
    for (const FilterChip& chip : chips_) {
        auto* frame = new QFrame(this);
        frame->setObjectName(QStringLiteral("filterChip"));
        frame->setProperty("negated", chip.negated);

        auto* chip_layout = new QHBoxLayout(frame);
        chip_layout->setContentsMargins(7, 2, 4, 2);
        chip_layout->setSpacing(3);

        const QString key_q =
            QString::fromUtf8(chip.key_label.data(), static_cast<int>(chip.key_label.size()));
        const QString val_q = elide_chip_value(chip.value_label);
        const QString full_val_q =
            QString::fromUtf8(chip.value_label.data(), static_cast<int>(chip.value_label.size()));
        const QString text = chip.negated ? QStringLiteral("-%1: %2").arg(key_q, val_q)
                                          : QStringLiteral("%1: %2").arg(key_q, val_q);

        auto* label_btn = new QToolButton(frame);
        label_btn->setObjectName(QStringLiteral("filterChipLabel"));
        label_btn->setText(text);
        label_btn->setFont(chip_font_);
        label_btn->setAutoRaise(true);
        label_btn->setFocusPolicy(Qt::NoFocus);
        label_btn->setCursor(Qt::PointingHandCursor);
        label_btn->setToolTip(QStringLiteral("%1%2: %3 (click to edit)")
                                  .arg(chip.negated ? QStringLiteral("-") : QString())
                                  .arg(key_q, full_val_q));
        const std::size_t s_start = chip.span_start;
        const std::size_t s_end = chip.span_end;
        connect(label_btn, &QToolButton::clicked, this,
                [this, s_start, s_end]() { emit edit_chip_requested(s_start, s_end); });

        auto* close_btn = new QToolButton(frame);
        close_btn->setObjectName(QStringLiteral("filterChipClose"));
        close_btn->setAutoRaise(true);
        close_btn->setFocusPolicy(Qt::NoFocus);
        close_btn->setCursor(Qt::PointingHandCursor);
        close_btn->setIcon(
            icon(IconId::Close, chip.negated ? t.status_danger : t.text_secondary, 11));
        close_btn->setIconSize(QSize(11, 11));
        close_btn->setFixedSize(16, 16);
        close_btn->setToolTip(QStringLiteral("Remove filter"));
        connect(close_btn, &QToolButton::clicked, this,
                [this, s_start, s_end]() { emit remove_chip_requested(s_start, s_end); });

        chip_layout->addWidget(label_btn);
        chip_layout->addWidget(close_btn);
        layout_->addWidget(frame);
    }

    if (chips_.size() >= 2) {
        auto* clear_btn = new QToolButton(this);
        clear_btn->setObjectName(QStringLiteral("clearChipsButton"));
        clear_btn->setText(QStringLiteral("Clear filters"));
        clear_btn->setFont(chip_font_);
        clear_btn->setAutoRaise(true);
        clear_btn->setFocusPolicy(Qt::NoFocus);
        clear_btn->setCursor(Qt::PointingHandCursor);
        connect(clear_btn, &QToolButton::clicked, this,
                [this]() { emit clear_all_chips_requested(); });
        layout_->addWidget(clear_btn);
    }

    if (!warnings_.empty()) {
        auto* warn_lbl = new QLabel(this);
        warn_lbl->setObjectName(QStringLiteral("filterWarningChip"));
        warn_lbl->setFont(chip_font_);
        const QString first_warn = QString::fromUtf8(
            warnings_.front().data(), static_cast<int>(warnings_.front().size()));
        warn_lbl->setText(first_warn);
        QString all_warns;
        for (std::size_t i = 0; i < warnings_.size(); ++i) {
            if (i > 0) {
                all_warns.append(QLatin1Char('\n'));
            }
            all_warns.append(QString::fromUtf8(
                warnings_[i].data(), static_cast<int>(warnings_[i].size())));
        }
        warn_lbl->setToolTip(all_warns);
        layout_->addWidget(warn_lbl);
    }

    layout_->addStretch(1);
    setVisible(true);
}

}  // namespace mouse
