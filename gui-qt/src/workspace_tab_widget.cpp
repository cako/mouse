#include "workspace_tab_widget.hpp"

#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionTab>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace mouse {

class PdfTabBar final : public QTabBar {
public:
    explicit PdfTabBar(QWidget* parent = nullptr) : QTabBar(parent) {
        setObjectName(QStringLiteral("workspacePdfTabBar"));
        setExpanding(false);
        setDrawBase(false);
        setDocumentMode(true);
        setUsesScrollButtons(true);
        setElideMode(Qt::ElideRight);
        setTabsClosable(false);
        setMovable(true);
        setMinimumWidth(0);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        setProperty("pdfActive", false);
        update_tab_metrics();
    }

    void update_tab_metrics() {
        QFont bold_font = font();
        bold_font.setWeight(QFont::DemiBold);
        const QFontMetrics fm(bold_font);
        min_tab_width_ = std::clamp(fm.averageCharWidth() * 8 + 64, 108, 180);
        max_tab_width_ = std::clamp(fm.averageCharWidth() * 28 + 84, 200, 340);
        tab_height_ = std::max(38, fm.height() + 22);
        unlock_and_recompute_width();
    }

    void lock_tab_width() {
        if (!width_locked_) {
            current_tab_width_ = std::clamp(current_tab_width_, min_tab_width_, max_tab_width_);
            width_locked_ = true;
        }
    }

    void unlock_and_recompute_width() {
        width_locked_ = false;
        recompute_tab_width();
    }

    void recompute_tab_width() {
        if (width_locked_) {
            return;
        }
        const int target = compute_target_tab_width();
        if (target == current_tab_width_) {
            return;
        }
        current_tab_width_ = target;
        relayout_tabs();
    }

    void set_selection_active(bool active) {
        if (selection_active_ == active) {
            return;
        }
        selection_active_ = active;
        setProperty("pdfActive", active);
        if (style() != nullptr) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }

    [[nodiscard]] bool is_selection_active() const {
        return selection_active_;
    }

    [[nodiscard]] QSize minimumSizeHint() const override {
        QSize sz = QTabBar::minimumSizeHint();
        sz.setWidth(0);
        return sz;
    }

protected:
    [[nodiscard]] QSize tabSizeHint(int /*index*/) const override {
        return QSize(current_tab_width_, tab_height_);
    }

    [[nodiscard]] QSize minimumTabSizeHint(int /*index*/) const override {
        return QSize(current_tab_width_, tab_height_);
    }

    void tabInserted(int index) override {
        QTabBar::tabInserted(index);
        // Opening a new tab unlocks any close-locked width so tabs fit dynamically.
        width_locked_ = false;
        const int target = compute_target_tab_width();
        if (target != current_tab_width_) {
            current_tab_width_ = target;
            relayout_tabs();
        }
    }

    void resizeEvent(QResizeEvent* event) override {
        width_locked_ = false;
        current_tab_width_ = compute_target_tab_width();
        QTabBar::resizeEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        QTabBar::leaveEvent(event);
        if (width_locked_) {
            unlock_and_recompute_width();
        }
    }

    void initStyleOption(QStyleOptionTab* option, int tab_index) const override {
        QTabBar::initStyleOption(option, tab_index);
        if (option != nullptr && !selection_active_) {
            option->state &= ~QStyle::State_Selected;
            option->selectedPosition = QStyleOptionTab::NotAdjacent;
        }
    }

private:
    [[nodiscard]] int compute_target_tab_width() const {
        const int n = count();
        if (n <= 0 || width() <= 0) {
            return max_tab_width_;
        }
        const int per_tab = width() / n;
        return std::clamp(per_tab, min_tab_width_, max_tab_width_);
    }

    void relayout_tabs() {
        updateGeometry();
        // Force QTabBar to invalidate its cached tab rects immediately.
        setElideMode(Qt::ElideNone);
        setElideMode(Qt::ElideRight);
        update();
    }

    int min_tab_width_ = 120;
    int max_tab_width_ = 260;
    int current_tab_width_ = 260;
    int tab_height_ = 38;
    bool width_locked_ = false;
    bool selection_active_ = false;
};

WorkspaceTabWidget::WorkspaceTabWidget(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("workspaceTabs"));

    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    tab_strip_ = new QWidget(this);
    tab_strip_->setObjectName(QStringLiteral("workspaceTabStrip"));
    auto* strip_layout = new QHBoxLayout(tab_strip_);
    strip_layout->setContentsMargins(0, 0, 0, 0);
    strip_layout->setSpacing(2);

    library_btn_ = new QToolButton(tab_strip_);
    library_btn_->setObjectName(QStringLiteral("pinnedLibraryTab"));
    library_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    library_btn_->setIconSize(QSize(14, 14));
    library_btn_->setCheckable(true);
    library_btn_->setAutoRaise(true);
    library_btn_->setFocusPolicy(Qt::NoFocus);
    library_btn_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);

    divider_ = new QFrame(tab_strip_);
    divider_->setObjectName(QStringLiteral("pinnedTabDivider"));
    divider_->setFrameShape(QFrame::NoFrame);
    divider_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    divider_->hide();

    pdf_tab_bar_ = new PdfTabBar(tab_strip_);

    strip_layout->addWidget(library_btn_, 0);
    strip_layout->addWidget(divider_, 0);
    strip_layout->addWidget(pdf_tab_bar_, 1);

    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("workspacePane"));

    root_layout->addWidget(tab_strip_, 0);
    root_layout->addWidget(stack_, 1);

    connect(library_btn_, &QToolButton::clicked, this, [this]() {
        library_btn_->setChecked(true);
        setCurrentIndex(0);
    });
    connect(pdf_tab_bar_, &QTabBar::tabBarClicked, this, [this](int pdf_idx) {
        if (pdf_idx >= 0) {
            setCurrentIndex(pdf_idx + pdf_tab_offset());
        }
    });
    connect(pdf_tab_bar_, &QTabBar::currentChanged, this, [this](int pdf_idx) {
        if (pdf_idx >= 0 && pdf_tab_bar_->is_selection_active()) {
            setCurrentIndex(pdf_idx + pdf_tab_offset());
        }
    });
    connect(pdf_tab_bar_, &QTabBar::tabCloseRequested, this, [this](int pdf_idx) {
        if (pdf_idx >= 0) {
            emit tabCloseRequested(pdf_idx + pdf_tab_offset());
        }
    });
    connect(pdf_tab_bar_, &QTabBar::tabMoved, this, [this](int from, int to) {
        const int offset = pdf_tab_offset();
        const int stack_from = from + offset;
        const int stack_to = to + offset;
        if (from == to || stack_from < offset || stack_to < offset ||
            stack_from >= stack_->count() || stack_to >= stack_->count()) {
            return;
        }
        QWidget* page = stack_->widget(stack_from);
        if (page == nullptr) {
            return;
        }
        {
            const QSignalBlocker blocker(stack_);
            stack_->removeWidget(page);
            stack_->insertWidget(stack_to, page);

            if (current_index_ == stack_from) {
                current_index_ = stack_to;
            } else if (stack_from < current_index_ && current_index_ <= stack_to) {
                --current_index_;
            } else if (stack_to <= current_index_ && current_index_ < stack_from) {
                ++current_index_;
            }
            if (current_index_ >= 0 && current_index_ < stack_->count()) {
                stack_->setCurrentIndex(current_index_);
            }
        }
        emit tabMoved(stack_from, stack_to);
    });

    update_pinned_tab_metrics();
}

void WorkspaceTabWidget::set_library_page(QWidget* page, const QString& label) {
    if (page == nullptr) {
        return;
    }

    library_btn_->setText(label);
    if (stack_->count() == 0) {
        stack_->addWidget(page);
    } else if (stack_->widget(0) != page) {
        QWidget* old_page = stack_->widget(0);
        stack_->removeWidget(old_page);
        old_page->deleteLater();
        stack_->insertWidget(0, page);
    }

    update_pinned_tab_metrics();
    update_divider_visibility();
    current_index_ = -1;
    setCurrentIndex(0);
}

void WorkspaceTabWidget::set_map_page(QWidget* page, const QString& label) {
    if (page == nullptr) {
        return;
    }

    if (map_btn_ == nullptr) {
        map_btn_ = new QToolButton(tab_strip_);
        map_btn_->setObjectName(QStringLiteral("pinnedMapTab"));
        map_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        map_btn_->setIconSize(QSize(14, 14));
        map_btn_->setCheckable(true);
        map_btn_->setAutoRaise(true);
        map_btn_->setFocusPolicy(Qt::NoFocus);
        map_btn_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        map_btn_->setFont(font());

        if (auto* strip_layout = qobject_cast<QHBoxLayout*>(tab_strip_->layout())) {
            strip_layout->insertWidget(1, map_btn_, 0);
        }

        connect(map_btn_, &QToolButton::clicked, this, [this]() {
            map_btn_->setChecked(true);
            setCurrentIndex(1);
        });

        stack_->insertWidget(1, page);
    } else if (stack_->widget(1) != page) {
        QWidget* old_page = stack_->widget(1);
        stack_->removeWidget(old_page);
        old_page->deleteLater();
        stack_->insertWidget(1, page);
    }

    map_btn_->setText(label);
    update_pinned_tab_metrics();
    update_divider_visibility();
}

int WorkspaceTabWidget::add_pdf_tab(QWidget* page, const QIcon& icon, const QString& label) {
    if (page == nullptr) {
        return -1;
    }

    const int stack_idx = stack_->addWidget(page);
    {
        const QSignalBlocker blocker(pdf_tab_bar_);
        pdf_tab_bar_->addTab(icon, label);
    }
    update_divider_visibility();
    return stack_idx;
}

void WorkspaceTabWidget::removeTab(int index) {
    const int offset = pdf_tab_offset();
    if (is_pinned_index(index) || index >= count()) {
        return;
    }

    QWidget* page = stack_->widget(index);
    if (page != nullptr) {
        stack_->removeWidget(page);
    }

    const int pdf_idx = index - offset;
    pdf_tab_bar_->lock_tab_width();
    {
        const QSignalBlocker blocker(pdf_tab_bar_);
        pdf_tab_bar_->removeTab(pdf_idx);
    }
    update_divider_visibility();

    if (is_pinned_index(current_index_)) {
        stack_->setCurrentIndex(current_index_);
        library_btn_->setChecked(current_index_ == 0);
        if (map_btn_ != nullptr) {
            map_btn_->setChecked(current_index_ == 1);
        }
        pdf_tab_bar_->set_selection_active(false);
        return;
    }

    if (index < current_index_) {
        const int next = current_index_ - 1;
        current_index_ = next;
        {
            const QSignalBlocker blocker(pdf_tab_bar_);
            if (pdf_tab_bar_->currentIndex() != next - offset) {
                pdf_tab_bar_->setCurrentIndex(next - offset);
            }
        }
        pdf_tab_bar_->set_selection_active(true);
        library_btn_->setChecked(false);
        if (map_btn_ != nullptr) {
            map_btn_->setChecked(false);
        }
        stack_->setCurrentIndex(next);
        emit currentChanged(next);
        return;
    }

    if (index > current_index_) {
        {
            const QSignalBlocker blocker(pdf_tab_bar_);
            if (pdf_tab_bar_->currentIndex() != current_index_ - offset) {
                pdf_tab_bar_->setCurrentIndex(current_index_ - offset);
            }
        }
        pdf_tab_bar_->set_selection_active(true);
        library_btn_->setChecked(false);
        if (map_btn_ != nullptr) {
            map_btn_->setChecked(false);
        }
        stack_->setCurrentIndex(current_index_);
        return;
    }

    const int next = (pdf_tab_bar_->count() == 0) ? 0 : std::min(index, stack_->count() - 1);
    current_index_ = -1;
    activate_index(next, false);
}

int WorkspaceTabWidget::pdf_tab_offset() const {
    return (map_btn_ != nullptr) ? 2 : 1;
}

bool WorkspaceTabWidget::is_pinned_index(int index) const {
    return index >= 0 && index < pdf_tab_offset();
}

int WorkspaceTabWidget::count() const {
    return stack_->count();
}

int WorkspaceTabWidget::currentIndex() const {
    return current_index_;
}

void WorkspaceTabWidget::setCurrentIndex(int index) {
    activate_index(index, true);
}

void WorkspaceTabWidget::activate_index(int index, bool ensure_tab_visible) {
    if (index < 0 || index >= count()) {
        return;
    }

    const int offset = pdf_tab_offset();
    const bool changed = (current_index_ != index);
    current_index_ = index;

    library_btn_->setChecked(index == 0);
    if (map_btn_ != nullptr) {
        map_btn_->setChecked(index == 1);
    }
    if (index < offset) {
        pdf_tab_bar_->set_selection_active(false);
        stack_->setCurrentIndex(index);
    } else {
        const int pdf_idx = index - offset;
        {
            const QSignalBlocker blocker(pdf_tab_bar_);
            if (ensure_tab_visible && pdf_tab_bar_->currentIndex() == pdf_idx &&
                pdf_tab_bar_->count() > 1 &&
                !pdf_tab_bar_->rect().contains(pdf_tab_bar_->tabRect(pdf_idx))) {
                const int temp_idx = (pdf_idx == 0) ? 1 : 0;
                pdf_tab_bar_->setCurrentIndex(temp_idx);
            }
            if (pdf_tab_bar_->currentIndex() != pdf_idx) {
                pdf_tab_bar_->setCurrentIndex(pdf_idx);
            }
        }
        pdf_tab_bar_->set_selection_active(true);
        stack_->setCurrentIndex(index);
    }

    if (changed) {
        emit currentChanged(index);
    }
}

QWidget* WorkspaceTabWidget::widget(int index) const {
    if (index < 0 || index >= count()) {
        return nullptr;
    }
    return stack_->widget(index);
}

QWidget* WorkspaceTabWidget::currentWidget() const {
    return widget(current_index_);
}

int WorkspaceTabWidget::indexOf(const QWidget* widget) const {
    return stack_->indexOf(const_cast<QWidget*>(widget));
}

void WorkspaceTabWidget::setTabIcon(int index, const QIcon& icon) {
    const int offset = pdf_tab_offset();
    if (index == 0) {
        library_btn_->setIcon(icon);
    } else if (map_btn_ != nullptr && index == 1) {
        map_btn_->setIcon(icon);
    } else if (index >= offset && index < count()) {
        pdf_tab_bar_->setTabIcon(index - offset, icon);
    }
}

void WorkspaceTabWidget::setTabToolTip(int index, const QString& tip) {
    const int offset = pdf_tab_offset();
    if (index == 0) {
        library_btn_->setToolTip(tip);
    } else if (map_btn_ != nullptr && index == 1) {
        map_btn_->setToolTip(tip);
    } else if (index >= offset && index < count()) {
        pdf_tab_bar_->setTabToolTip(index - offset, tip);
    }
}

void WorkspaceTabWidget::setTabButton(int index, QTabBar::ButtonPosition pos, QWidget* widget) {
    const int offset = pdf_tab_offset();
    if (index >= offset && index < count()) {
        pdf_tab_bar_->setTabButton(index - offset, pos, widget);
    }
}

QWidget* WorkspaceTabWidget::tabButton(int index, QTabBar::ButtonPosition pos) const {
    const int offset = pdf_tab_offset();
    if (index >= offset && index < count()) {
        return pdf_tab_bar_->tabButton(index - offset, pos);
    }
    return nullptr;
}

QTabBar* WorkspaceTabWidget::pdf_tab_bar() const {
    return pdf_tab_bar_;
}

QToolButton* WorkspaceTabWidget::library_tab_button() const {
    return library_btn_;
}

QToolButton* WorkspaceTabWidget::map_tab_button() const {
    return map_btn_;
}

void WorkspaceTabWidget::apply_ui_font(const QFont& font) {
    setFont(font);
    library_btn_->setFont(font);
    if (map_btn_ != nullptr) {
        map_btn_->setFont(font);
    }
    pdf_tab_bar_->setFont(font);
    pdf_tab_bar_->update_tab_metrics();
    update_pinned_tab_metrics();
}

void WorkspaceTabWidget::keyPressEvent(QKeyEvent* event) {
    if (event != nullptr && (event->modifiers() & Qt::ControlModifier) != 0 && count() > 1) {
        if (event->key() == Qt::Key_Tab) {
            setCurrentIndex((currentIndex() + 1) % count());
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Backtab) {
            setCurrentIndex((currentIndex() - 1 + count()) % count());
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

void WorkspaceTabWidget::update_divider_visibility() {
    divider_->setVisible(pdf_tab_bar_->count() > 0);
}

void WorkspaceTabWidget::update_pinned_tab_metrics() {
    auto update_btn = [](QToolButton* btn) {
        if (btn == nullptr) {
            return;
        }
        QFont bold_font = btn->font();
        bold_font.setWeight(QFont::DemiBold);
        const QFontMetrics bold_fm(bold_font);
        const int text_w = bold_fm.horizontalAdvance(btn->text());
        const int icon_w = btn->iconSize().width();
        btn->setMinimumWidth(text_w + icon_w + 36);
        btn->setMinimumHeight(std::max(38, bold_fm.height() + 22));
    };
    update_btn(library_btn_);
    update_btn(map_btn_);
}

}  // namespace mouse
