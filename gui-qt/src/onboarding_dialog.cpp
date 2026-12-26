#include "onboarding_dialog.hpp"

#include "theme.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEasingCurve>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <algorithm>
#include <array>

namespace mouse {

namespace {

constexpr auto kDefaultLibraryDir = "~/Mouseion";
constexpr auto kDefaultInboxDir = "~/Mouseion/Inbox";
constexpr auto kDefaultTemplate = "{author} - {year} - {title}";

constexpr std::array<const char*, 3> kSlideKeys = {
    "library",
    "reader",
    "map",
};

constexpr std::array<const char*, 3> kSlideButtonLabels = {
    "Library && AI Search",
    "Built-in Reader",
    "Topic Map",
};

constexpr std::array<const char*, 3> kSlideHeadlines = {
    "Your Research Library, Supercharged",
    "Distraction-Free Tabbed Reader",
    "Interactive Semantic Topic Map",
};

constexpr std::array<const char*, 3> kSlideDescriptions = {
    "<div style='line-height:150%;'>"
    "• <b>Instant FTS5 search</b> across titles, authors, abstracts, and full PDF/DjVu text.<br/>"
    "• <b>Auto-metadata &amp; citations:</b> fetch DOIs, arXiv IDs, ISBNs, and reference graphs automatically.<br/>"
    "• <b>AI Free-Text Search:</b> ask natural-language questions grounded directly in your own papers."
    "</div>",
    "<div style='line-height:150%;'>"
    "• <b>Native PDF &amp; DjVu viewer</b> with multi-tab reading and automatic reading-position sync.<br/>"
    "• <b>Smart theming:</b> Normal, Sepia, and Dark reading modes plus collapsible document outlines.<br/>"
    "• <b>Fast navigation:</b> smooth high-DPI rendering, zoom presets, and click-to-jump references."
    "</div>",
    "<div style='line-height:150%;'>"
    "• <b>Visual clustering:</b> see your entire library grouped into overlapping research neighborhoods.<br/>"
    "• <b>Explore related papers:</b> filter by topic group, zoom into clusters, and open papers directly.<br/>"
    "• <b>Powered by Gemini Embedding 2:</b> add a Gemini or OpenRouter key in Step 3 to generate your map."
    "</div>",
};

QString expand_tilde_qstring(const QString& raw) {
    if (raw == QLatin1String("~")) {
        return QDir::homePath();
    }
    if (raw.startsWith(QLatin1String("~/"))) {
        return QDir::homePath() + raw.mid(1);
    }
    return raw;
}

QString onboarding_asset_path(int slide_index, bool is_dark) {
    const int clamped = std::clamp(slide_index, 0, 2);
    return QStringLiteral(":/onboarding/%1-%2.jpg")
        .arg(QLatin1String(kSlideKeys[static_cast<std::size_t>(clamped)]),
             is_dark ? QStringLiteral("dark") : QStringLiteral("light"));
}

/// Renders a crisp full-width rounded banner cropped from a screenshot with zero
/// dark scrim so secondary steps stay bright and properly aligned at any dialog width.
void apply_cropped_banner(QLabel* label,
                          int slide_index,
                          bool is_dark,
                          const QRectF& norm_crop,
                          int fallback_w) {
    if (label == nullptr) {
        return;
    }
    const QPixmap src(onboarding_asset_path(slide_index, is_dark));
    if (src.isNull()) {
        label->clear();
        return;
    }
    const QRect crop_px(static_cast<int>(norm_crop.x() * src.width()),
                        static_cast<int>(norm_crop.y() * src.height()),
                        static_cast<int>(norm_crop.width() * src.width()),
                        static_cast<int>(norm_crop.height() * src.height()));
    const QPixmap cropped = src.copy(crop_px.intersected(src.rect()));
    const int target_w = std::max(label->width() > 40 ? label->width() : fallback_w, 160);
    const int target_h = std::max(label->height(), 96);
    const qreal dpr = label->devicePixelRatioF();
    QPixmap out(static_cast<int>(target_w * dpr), static_cast<int>(target_h * dpr));
    out.setDevicePixelRatio(dpr);
    out.fill(Qt::transparent);

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, target_w, target_h), 8.0, 8.0);
    p.setClipPath(clip);

    const QSizeF sz =
        QSizeF(cropped.size()).scaled(QSizeF(target_w, target_h), Qt::KeepAspectRatioByExpanding);
    const QPointF offset((target_w - sz.width()) * 0.5, (target_h - sz.height()) * 0.5);
    p.drawPixmap(QRectF(offset, sz), cropped, QRectF(cropped.rect()));

    const ThemeTokens& t = ThemeManager::instance().tokens();
    p.setClipping(false);
    p.setPen(QPen(t.border_subtle, 1.0));
    p.drawRoundedRect(QRectF(0.5, 0.5, target_w - 1.0, target_h - 1.0), 8.0, 8.0);
    p.end();

    label->setPixmap(out);
}

}  // namespace

/// Thin animated step progress bar along the top of the wizard.
class OnboardingProgressBar final : public QWidget {
public:
    explicit OnboardingProgressBar(QWidget* parent = nullptr)
        : QWidget(parent), anim_(new QVariantAnimation(this)) {
        setFixedHeight(4);
        anim_->setDuration(300);
        anim_->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& val) {
            fraction_ = val.toDouble();
            update();
        });
    }

    void set_progress(double target, bool animate) {
        target = std::clamp(target, 0.0, 1.0);
        anim_->stop();
        if (!animate) {
            fraction_ = target;
            update();
            return;
        }
        anim_->setStartValue(fraction_);
        anim_->setEndValue(target);
        anim_->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const ThemeTokens& t = ThemeManager::instance().tokens();
        p.setPen(Qt::NoPen);
        p.setBrush(t.bg_well);
        p.drawRoundedRect(rect(), 2.0, 2.0);

        const double w = width() * fraction_;
        if (w > 1.0) {
            p.setBrush(t.accent);
            p.drawRoundedRect(QRectF(0, 0, w, height()), 2.0, 2.0);
        }
    }

private:
    QVariantAnimation* anim_ = nullptr;
    double fraction_ = 0.25;
};

/// Animated screenshot showcase with Ken Burns motion, crossfade slide transitions,
/// and interactive click-to-zoom inspection.
class OnboardingShowcase final : public QWidget {
    Q_OBJECT

public:
    explicit OnboardingShowcase(QWidget* parent = nullptr)
        : QWidget(parent),
          ken_burns_anim_(new QVariantAnimation(this)),
          crossfade_anim_(new QVariantAnimation(this)),
          zoom_anim_(new QVariantAnimation(this)) {
        setMinimumHeight(250);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);

        ken_burns_anim_->setStartValue(0.0);
        ken_burns_anim_->setEndValue(1.0);
        ken_burns_anim_->setDuration(8500);
        ken_burns_anim_->setEasingCurve(QEasingCurve::InOutSine);
        connect(ken_burns_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            kb_t_ = v.toDouble();
            update();
        });
        connect(ken_burns_anim_, &QVariantAnimation::finished, this, [this]() {
            kb_forward_ = !kb_forward_;
            ken_burns_anim_->setStartValue(kb_forward_ ? 0.0 : 1.0);
            ken_burns_anim_->setEndValue(kb_forward_ ? 1.0 : 0.0);
            ken_burns_anim_->start();
        });

        crossfade_anim_->setDuration(420);
        crossfade_anim_->setEasingCurve(QEasingCurve::OutCubic);
        connect(crossfade_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            fade_t_ = v.toDouble();
            update();
        });

        zoom_anim_->setDuration(280);
        zoom_anim_->setEasingCurve(QEasingCurve::OutCubic);
        connect(zoom_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            user_zoom_ = v.toDouble();
            update();
        });

        reload_pixmaps();
        ken_burns_anim_->start();
    }

    [[nodiscard]] int current_slide() const noexcept { return current_slide_; }
    [[nodiscard]] bool is_zoomed() const noexcept { return zoomed_; }
    [[nodiscard]] bool is_hovered() const noexcept { return hovered_; }

    void set_slide(int index, bool animate = true) {
        const int next = std::clamp(index, 0, 2);
        if (next == current_slide_) {
            return;
        }
        prev_slide_ = current_slide_;
        current_slide_ = next;
        if (zoomed_) {
            toggle_zoom(QPointF(0.5, 0.5), false);
        }
        if (animate) {
            crossfade_anim_->stop();
            fade_t_ = 0.0;
            crossfade_anim_->setStartValue(0.0);
            crossfade_anim_->setEndValue(1.0);
            crossfade_anim_->start();
        } else {
            fade_t_ = 1.0;
            update();
        }
        emit slide_changed(current_slide_);
    }

    void reload_pixmaps() {
        const bool is_dark = ThemeManager::instance().tokens().is_dark;
        for (std::size_t i = 0; i < 3; ++i) {
            pixmaps_[i] = QPixmap(onboarding_asset_path(static_cast<int>(i), is_dark));
        }
        update();
    }

    void toggle_zoom(const QPointF& norm_focus, bool zoomed) {
        zoomed_ = zoomed;
        if (zoomed_) {
            // Ensure any in-flight slide crossfade completes immediately when zooming in.
            crossfade_anim_->stop();
            fade_t_ = 1.0;
        }
        focus_ = QPointF(std::clamp(norm_focus.x(), 0.15, 0.85),
                         std::clamp(norm_focus.y(), 0.15, 0.85));
        zoom_anim_->stop();
        zoom_anim_->setStartValue(user_zoom_);
        zoom_anim_->setEndValue(zoomed_ ? 1.65 : 1.0);
        zoom_anim_->start();
        setCursor(zoomed_ ? Qt::ClosedHandCursor : Qt::PointingHandCursor);
    }

signals:
    void slide_changed(int index);

protected:
    void enterEvent(QEnterEvent*) override {
        hovered_ = true;
        update();
    }

    void leaveEvent(QEvent*) override {
        hovered_ = false;
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (zoomed_ && width() > 0 && height() > 0) {
            const QPointF pos = event->position();
            focus_ = QPointF(std::clamp(pos.x() / width(), 0.12, 0.88),
                             std::clamp(pos.y() / height(), 0.12, 0.88));
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && width() > 0 && height() > 0) {
            const QPointF pos = event->position();
            const QPointF norm(pos.x() / width(), pos.y() / height());
            toggle_zoom(norm, !zoomed_);
        }
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const ThemeTokens& t = ThemeManager::instance().tokens();
        const QRectF bounds(1.0, 1.0, width() - 2.0, height() - 2.0);
        QPainterPath clip;
        clip.addRoundedRect(bounds, 10.0, 10.0);
        p.setClipPath(clip);
        p.fillRect(bounds, t.bg_well);

        const auto draw_slide = [&](int idx, double opacity) {
            if (idx < 0 || idx >= 3 || opacity <= 0.01) {
                return;
            }
            const QPixmap& pm = pixmaps_[static_cast<std::size_t>(idx)];
            if (pm.isNull()) {
                return;
            }

            // Combine subtle Ken Burns motion with interactive click-to-zoom.
            const double kb_zoom = 1.0 + 0.08 * kb_t_;
            const double total_zoom = kb_zoom * user_zoom_;
            const QSizeF base = QSizeF(pm.size()).scaled(bounds.size(), Qt::KeepAspectRatioByExpanding);
            const QSizeF drawn(base.width() * total_zoom, base.height() * total_zoom);

            // Pan gently during Ken Burns, or track pointer focal point when zoomed.
            const double pan_x = (idx == 1 ? 0.50 : 0.42 + 0.14 * kb_t_);
            const double pan_y = (idx == 2 ? 0.48 : 0.42 + 0.10 * kb_t_);
            const double fx = (user_zoom_ > 1.05) ? focus_.x() : pan_x;
            const double fy = (user_zoom_ > 1.05) ? focus_.y() : pan_y;

            const double dx = bounds.left() + (bounds.width() - drawn.width()) * fx;
            const double dy = bounds.top() + (bounds.height() - drawn.height()) * fy;

            p.setOpacity(opacity);
            p.drawPixmap(QRectF(dx, dy, drawn.width(), drawn.height()), pm, QRectF(pm.rect()));
        };

        if (fade_t_ < 0.999) {
            draw_slide(prev_slide_, 1.0);
            draw_slide(current_slide_, fade_t_);
        } else {
            draw_slide(current_slide_, 1.0);
        }

        p.setOpacity(1.0);

        // Subtle zoom hint badge in the bottom-right corner on hover or while zoomed.
        if (hovered_ || zoomed_) {
            const QString badge_text =
                zoomed_ ? QStringLiteral("Click to reset zoom") : QStringLiteral("Click to zoom");
            QFont f = p.font();
            f.setPointSizeF(std::max(8.5, f.pointSizeF() - 1.0));
            p.setFont(f);
            const QFontMetrics fm(f);
            const int bw = fm.horizontalAdvance(badge_text) + 18;
            const int bh = fm.height() + 8;
            const QRectF badge_rect(bounds.right() - bw - 10, bounds.bottom() - bh - 10, bw, bh);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(15, 18, 24, 185));
            p.drawRoundedRect(badge_rect, bh * 0.5, bh * 0.5);
            p.setPen(QColor(240, 243, 248));
            p.drawText(badge_rect, Qt::AlignCenter, badge_text);
        }

        p.setClipping(false);
        p.setPen(QPen(t.border_subtle, 1.0));
        p.drawRoundedRect(bounds.adjusted(0.5, 0.5, -0.5, -0.5), 10.0, 10.0);
    }

private:
    std::array<QPixmap, 3> pixmaps_{};
    QVariantAnimation* ken_burns_anim_ = nullptr;
    QVariantAnimation* crossfade_anim_ = nullptr;
    QVariantAnimation* zoom_anim_ = nullptr;
    int prev_slide_ = 0;
    int current_slide_ = 0;
    double kb_t_ = 0.0;
    bool kb_forward_ = true;
    double fade_t_ = 1.0;
    double user_zoom_ = 1.0;
    bool zoomed_ = false;
    bool hovered_ = false;
    QPointF focus_{0.5, 0.5};
};

/// Animated circular check badge displayed on the final "All Set" step.
class CheckBadgeWidget final : public QWidget {
public:
    explicit CheckBadgeWidget(QWidget* parent = nullptr)
        : QWidget(parent), anim_(new QVariantAnimation(this)) {
        setFixedSize(64, 64);
        anim_->setDuration(520);
        anim_->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            progress_ = v.toDouble();
            update();
        });
    }

    void play() {
        anim_->stop();
        progress_ = 0.0;
        anim_->setStartValue(0.0);
        anim_->setEndValue(1.0);
        anim_->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const ThemeTokens& t = ThemeManager::instance().tokens();

        const double circle_t = std::clamp(progress_ / 0.55, 0.0, 1.0);
        const double radius = (width() * 0.44) * (0.65 + 0.35 * circle_t);
        const QPointF center(width() * 0.5, height() * 0.5);

        p.setPen(Qt::NoPen);
        QColor bg = t.accent;
        bg.setAlphaF(0.16 * circle_t);
        p.setBrush(bg);
        p.drawEllipse(center, radius + 4.0, radius + 4.0);

        p.setBrush(t.accent);
        p.setOpacity(circle_t);
        p.drawEllipse(center, radius, radius);

        const double check_t = std::clamp((progress_ - 0.35) / 0.65, 0.0, 1.0);
        if (check_t > 0.01) {
            p.setOpacity(1.0);
            QPen pen(t.text_on_accent, 4.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            const QPointF p0(center.x() - 12, center.y() + 1);
            const QPointF p1(center.x() - 3, center.y() + 10);
            const QPointF p2(center.x() + 13, center.y() - 9);
            QPainterPath path;
            path.moveTo(p0);
            if (check_t < 0.45) {
                const double u = check_t / 0.45;
                path.lineTo(p0 + (p1 - p0) * u);
            } else {
                const double u = (check_t - 0.45) / 0.55;
                path.lineTo(p1);
                path.lineTo(p1 + (p2 - p1) * u);
            }
            p.drawPath(path);
        }
    }

private:
    QVariantAnimation* anim_ = nullptr;
    double progress_ = 1.0;
};

OnboardingDialog::OnboardingDialog(QWidget* parent,
                                   std::filesystem::path config_path,
                                   bool allow_keyring)
    : QDialog(parent),
      config_path_(config_path.empty()
                       ? std::filesystem::path(QDir::homePath().toStdString()) / ".mouse" /
                             "config.json"
                       : std::move(config_path)),
      allow_keyring_(allow_keyring) {
    setWindowTitle(QStringLiteral("Welcome to Mouse"));
    setModal(true);
    setup_ui();
    load_existing_config();
    update_provider_link();
    update_optional_keys_note();
    update_preview_banners();
    update_step_ui(false);
}

void OnboardingDialog::setup_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(make_dialog_title_bar(this, QStringLiteral("Welcome to Mouse")));

    auto* root = new QVBoxLayout();
    root->setContentsMargins(24, 16, 24, 20);
    root->setSpacing(14);
    outer->addLayout(root, 1);

    // Step indicator pills + smooth progress bar
    auto* step_row = new QHBoxLayout();
    step_row->setSpacing(8);
    constexpr std::array<const char*, StepCount> kStepLabels = {
        "1. Tour",
        "2. Folders",
        "3. AI Keys",
        "4. Ready",
    };
    for (int i = 0; i < StepCount; ++i) {
        auto* pill = new QPushButton(QString::fromUtf8(kStepLabels[static_cast<std::size_t>(i)]), this);
        pill->setObjectName(QStringLiteral("onboardingStepPill%1").arg(i));
        pill->setCheckable(true);
        pill->setFlat(true);
        pill->setFocusPolicy(Qt::NoFocus);
        pill->setCursor(Qt::PointingHandCursor);
        QFont pf = pill->font();
        pf.setPointSizeF(std::max(10.5, pf.pointSizeF() + 1.0));
        pill->setFont(pf);
        connect(pill, &QPushButton::clicked, this, [this, i]() { set_step(i, true); });
        step_pills_[static_cast<std::size_t>(i)] = pill;
        step_row->addWidget(pill);
    }
    step_row->addStretch(1);
    root->addLayout(step_row);

    progress_bar_ = new OnboardingProgressBar(this);
    progress_bar_->setObjectName(QStringLiteral("onboardingProgressBar"));
    root->addWidget(progress_bar_);

    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("onboardingStack"));
    stack_->addWidget(build_tour_page());
    stack_->addWidget(build_folders_page());
    stack_->addWidget(build_keys_page());
    stack_->addWidget(build_ready_page());

    for (int i = 0; i < StepCount; ++i) {
        auto* eff = new QGraphicsOpacityEffect(stack_->widget(i));
        eff->setOpacity(1.0);
        eff->setEnabled(false);
        stack_->widget(i)->setGraphicsEffect(eff);
        page_effects_[static_cast<std::size_t>(i)] = eff;
    }
    root->addWidget(stack_, 1);

    page_fade_anim_ = new QVariantAnimation(this);
    page_fade_anim_->setDuration(220);
    page_fade_anim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(page_fade_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const int idx = stack_->currentIndex();
        if (idx >= 0 && idx < StepCount) {
            auto* eff = page_effects_[static_cast<std::size_t>(idx)];
            eff->setOpacity(v.toDouble());
        }
    });
    connect(page_fade_anim_, &QVariantAnimation::finished, this, [this]() {
        const int idx = stack_->currentIndex();
        if (idx >= 0 && idx < StepCount) {
            auto* eff = page_effects_[static_cast<std::size_t>(idx)];
            eff->setOpacity(1.0);
            eff->setEnabled(false);
        }
    });

    error_label_ = new QLabel(this);
    error_label_->setObjectName(QStringLiteral("onboardingErrorLabel"));
    error_label_->setWordWrap(true);
    error_label_->hide();
    root->addWidget(error_label_);

    // Footer buttons
    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(8);

    skip_btn_ = new QPushButton(QStringLiteral("Skip for now"), this);
    skip_btn_->setObjectName(QStringLiteral("onboardingSkipBtn"));
    connect(skip_btn_, &QPushButton::clicked, this, &QDialog::reject);

    back_btn_ = new QPushButton(QStringLiteral("Back"), this);
    back_btn_->setObjectName(QStringLiteral("onboardingBackBtn"));
    connect(back_btn_, &QPushButton::clicked, this, [this]() {
        if (current_step() == TourStep && showcase_ != nullptr && showcase_->current_slide() > 0) {
            showcase_->set_slide(showcase_->current_slide() - 1, true);
            return;
        }
        if (current_step() > 0) {
            if (current_step() == FoldersStep && showcase_ != nullptr) {
                showcase_->set_slide(2, false);
            }
            set_step(current_step() - 1, true);
        }
    });

    next_btn_ = new QPushButton(QStringLiteral("Next"), this);
    next_btn_->setObjectName(QStringLiteral("onboardingNextBtn"));
    connect(next_btn_, &QPushButton::clicked, this, &OnboardingDialog::on_primary_clicked);

    start_btn_ = new QPushButton(QStringLiteral("Get Started"), this);
    start_btn_->setObjectName(QStringLiteral("primaryButton"));
    start_btn_->setDefault(true);
    connect(start_btn_, &QPushButton::clicked, this, &OnboardingDialog::on_primary_clicked);

    btn_row->addWidget(skip_btn_);
    btn_row->addStretch(1);
    btn_row->addWidget(back_btn_);
    btn_row->addWidget(next_btn_);
    btn_row->addWidget(start_btn_);
    root->addLayout(btn_row);

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        if (showcase_ != nullptr) {
            showcase_->reload_pixmaps();
        }
        update_provider_link();
        update_optional_keys_note();
        update_preview_banners();
        update_step_ui(false);
    });

    setMinimumSize(780, 600);
    resize(840, 650);
}

QWidget* OnboardingDialog::build_tour_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 6, 0, 0);
    lay->setSpacing(12);

    auto* carousel_row = new QHBoxLayout();
    carousel_row->setSpacing(10);

    auto style_arrow = [](QToolButton* btn) {
        QFont af = btn->font();
        af.setPointSizeF(18.0);
        af.setWeight(QFont::DemiBold);
        btn->setFont(af);
        btn->setFixedSize(36, 76);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
    };

    prev_slide_btn_ = new QToolButton(page);
    prev_slide_btn_->setObjectName(QStringLiteral("onboardingPrevSlideBtn"));
    prev_slide_btn_->setText(QString::fromUtf8("\xe2\x80\xb9"));
    prev_slide_btn_->setToolTip(QStringLiteral("Previous screenshot"));
    style_arrow(prev_slide_btn_);
    connect(prev_slide_btn_, &QToolButton::clicked, this, [this]() {
        if (showcase_->current_slide() > 0) {
            showcase_->set_slide(showcase_->current_slide() - 1, true);
        }
    });

    showcase_ = new OnboardingShowcase(page);
    showcase_->setObjectName(QStringLiteral("onboardingShowcase"));

    next_slide_btn_ = new QToolButton(page);
    next_slide_btn_->setObjectName(QStringLiteral("onboardingNextSlideBtn"));
    next_slide_btn_->setText(QString::fromUtf8("\xe2\x80\xba"));
    next_slide_btn_->setToolTip(QStringLiteral("Next screenshot"));
    style_arrow(next_slide_btn_);
    connect(next_slide_btn_, &QToolButton::clicked, this, [this]() {
        if (showcase_->current_slide() < 2) {
            showcase_->set_slide(showcase_->current_slide() + 1, true);
        }
    });

    carousel_row->addWidget(prev_slide_btn_, 0, Qt::AlignVCenter);
    carousel_row->addWidget(showcase_, 1);
    carousel_row->addWidget(next_slide_btn_, 0, Qt::AlignVCenter);
    lay->addLayout(carousel_row, 1);

    auto* tab_row = new QHBoxLayout();
    tab_row->setSpacing(10);
    tab_row->addStretch(1);
    for (int i = 0; i < 3; ++i) {
        auto* btn = new QPushButton(
            QString::fromUtf8(kSlideButtonLabels[static_cast<std::size_t>(i)]), page);
        btn->setObjectName(QStringLiteral("onboardingSlideBtn%1").arg(i));
        btn->setCheckable(true);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
        QFont bf = btn->font();
        bf.setPointSizeF(std::max(10.5, bf.pointSizeF() + 1.0));
        btn->setFont(bf);
        btn->setMinimumHeight(32);
        connect(btn, &QPushButton::clicked, this, [this, i]() {
            showcase_->set_slide(i, true);
        });
        slide_buttons_[static_cast<std::size_t>(i)] = btn;
        tab_row->addWidget(btn);
    }
    tab_row->addStretch(1);
    lay->addLayout(tab_row);

    auto* desc_card = new QFrame(page);
    desc_card->setObjectName(QStringLiteral("inspectorCard"));
    auto* desc_lay = new QVBoxLayout(desc_card);
    desc_lay->setContentsMargins(16, 12, 16, 12);
    desc_lay->setSpacing(6);

    showcase_headline_ = new QLabel(desc_card);
    showcase_headline_->setObjectName(QStringLiteral("sectionHeading"));
    QFont hl_font = showcase_headline_->font();
    hl_font.setPointSizeF(std::max(12.5, hl_font.pointSizeF() + 2.5));
    hl_font.setWeight(QFont::DemiBold);
    showcase_headline_->setFont(hl_font);
    desc_lay->addWidget(showcase_headline_);

    showcase_caption_ = new QLabel(desc_card);
    showcase_caption_->setObjectName(QStringLiteral("onboardingShowcaseCaption"));
    showcase_caption_->setTextFormat(Qt::RichText);
    showcase_caption_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    showcase_caption_->setWordWrap(true);
    QFont cap_font = showcase_caption_->font();
    cap_font.setPointSizeF(std::max(10.5, cap_font.pointSizeF() + 1.0));
    showcase_caption_->setFont(cap_font);
    desc_lay->addWidget(showcase_caption_);

    lay->addWidget(desc_card);

    connect(showcase_, &OnboardingShowcase::slide_changed, this,
            &OnboardingDialog::update_showcase_caption);
    update_showcase_caption(0);

    return page;
}

QWidget* OnboardingDialog::build_folders_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 6, 0, 0);
    lay->setSpacing(16);

    folders_banner_ = new QLabel(page);
    folders_banner_->setFixedHeight(112);
    folders_banner_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    folders_banner_->setAlignment(Qt::AlignCenter);
    folders_banner_->setScaledContents(false);
    lay->addWidget(folders_banner_);

    auto* heading = new QLabel(QStringLiteral("Choose Your Library Folders"), page);
    heading->setObjectName(QStringLiteral("sectionHeading"));
    QFont f_hf = heading->font();
    f_hf.setPointSizeF(std::max(13.0, f_hf.pointSizeF() + 3.0));
    f_hf.setWeight(QFont::DemiBold);
    heading->setFont(f_hf);
    lay->addWidget(heading);

    auto* intro = new QLabel(
        QStringLiteral("<div style='line-height:150%;'>"
                       "Mouse keeps your PDFs neatly organized inside your Library folder and "
                       "automatically imports anything dropped into your Inbox."
                       "</div>"),
        page);
    intro->setTextFormat(Qt::RichText);
    QFont f_if = intro->font();
    f_if.setPointSizeF(std::max(10.5, f_if.pointSizeF() + 1.0));
    intro->setFont(f_if);
    intro->setWordWrap(true);
    lay->addWidget(intro);

    auto* folders_card = new QFrame(page);
    folders_card->setObjectName(QStringLiteral("inspectorCard"));
    auto* folders_lay = new QVBoxLayout(folders_card);
    folders_lay->setContentsMargins(18, 16, 18, 16);
    folders_lay->setSpacing(14);

    auto* form = new QFormLayout();
    form->setSpacing(10);

    auto make_folder_row = [this, folders_card](QLineEdit*& edit, const QString& obj_name,
                                                const QString& title) {
        auto* row = new QHBoxLayout();
        row->setSpacing(6);
        edit = new QLineEdit(folders_card);
        edit->setObjectName(obj_name);
        auto* browse = new QPushButton(QStringLiteral("Browse..."), folders_card);
        browse->setFocusPolicy(Qt::NoFocus);
        connect(browse, &QPushButton::clicked, this, [this, edit, title]() {
            const QString start = expand_tilde_qstring(edit->text().trimmed());
            const QString picked = QFileDialog::getExistingDirectory(this, title, start);
            if (!picked.isEmpty()) {
                edit->setText(picked);
            }
        });
        row->addWidget(edit, 1);
        row->addWidget(browse);
        return row;
    };

    form->addRow(QStringLiteral("Library folder:"),
                 make_folder_row(library_dir_edit_, QStringLiteral("onboardingLibraryDirInput"),
                                 QStringLiteral("Choose Library Folder")));
    form->addRow(QStringLiteral("Inbox folder:"),
                 make_folder_row(inbox_dir_edit_, QStringLiteral("onboardingInboxDirInput"),
                                 QStringLiteral("Choose Inbox Folder")));
    folders_lay->addLayout(form);

    watch_inbox_check_ = new QCheckBox(
        QStringLiteral("Automatically watch Inbox and import new PDFs"), folders_card);
    watch_inbox_check_->setObjectName(QStringLiteral("onboardingWatchInboxCheck"));
    watch_inbox_check_->setChecked(true);
    folders_lay->addWidget(watch_inbox_check_);
    lay->addWidget(folders_card);
    lay->addStretch(1);

    return page;
}

QWidget* OnboardingDialog::build_keys_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 6, 0, 0);
    lay->setSpacing(16);

    keys_banner_ = new QLabel(page);
    keys_banner_->setFixedHeight(112);
    keys_banner_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    keys_banner_->setAlignment(Qt::AlignCenter);
    keys_banner_->setScaledContents(false);
    lay->addWidget(keys_banner_);

    auto* heading = new QLabel(QStringLiteral("Unlock Topic Map & AI Search with Embeddings"), page);
    heading->setObjectName(QStringLiteral("sectionHeading"));
    QFont k_hf = heading->font();
    k_hf.setPointSizeF(std::max(13.0, k_hf.pointSizeF() + 3.0));
    k_hf.setWeight(QFont::DemiBold);
    heading->setFont(k_hf);
    lay->addWidget(heading);

    auto* intro = new QLabel(
        QStringLiteral("<div style='line-height:150%;'>"
                       "<b>Map empty? You need embeddings.</b> Embeddings capture the semantic "
                       "meaning of your documents — grouping related papers on the Topic Map and "
                       "powering natural-language AI search.<br/><br/>"
                       "Mouse uses <b>Gemini Embedding 2</b>, available via a <b>Gemini</b> key "
                       "(Google AI Studio) or an <b>OpenRouter</b> key. This is optional — you "
                       "can skip and add a key anytime in Settings."
                       "</div>"),
        page);
    intro->setObjectName(QStringLiteral("onboardingEmbeddingsNote"));
    intro->setTextFormat(Qt::RichText);
    QFont k_if = intro->font();
    k_if.setPointSizeF(std::max(10.5, k_if.pointSizeF() + 1.0));
    intro->setFont(k_if);
    intro->setWordWrap(true);
    lay->addWidget(intro);

    auto* ai_card = new QFrame(page);
    ai_card->setObjectName(QStringLiteral("inspectorCard"));
    auto* ai_lay = new QVBoxLayout(ai_card);
    ai_lay->setContentsMargins(18, 16, 18, 16);
    ai_lay->setSpacing(12);

    auto* key_row = new QHBoxLayout();
    key_row->setSpacing(6);

    provider_combo_ = new QComboBox(ai_card);
    provider_combo_->setObjectName(QStringLiteral("onboardingProviderCombo"));
    provider_combo_->addItem(QStringLiteral("Gemini"), static_cast<int>(ApiService::Gemini));
    provider_combo_->addItem(QStringLiteral("OpenRouter"), static_cast<int>(ApiService::OpenRouter));
    connect(provider_combo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) {
                update_provider_link();
                api_key_edit_->setPlaceholderText(
                    provider_combo_->currentData().toInt() == static_cast<int>(ApiService::OpenRouter)
                        ? QStringLiteral("Paste OPENROUTER_API_KEY (sk-or-...)")
                        : QStringLiteral("Paste GEMINI_API_KEY (AIza...)"));
            });

    api_key_edit_ = new QLineEdit(ai_card);
    api_key_edit_->setObjectName(QStringLiteral("onboardingApiKeyInput"));
    api_key_edit_->setEchoMode(QLineEdit::Password);
    api_key_edit_->setClearButtonEnabled(true);
    api_key_edit_->setPlaceholderText(QStringLiteral("Paste GEMINI_API_KEY (AIza...)"));

    visibility_btn_ = new QToolButton(ai_card);
    visibility_btn_->setObjectName(QStringLiteral("onboardingKeyVisibilityBtn"));
    visibility_btn_->setCheckable(true);
    visibility_btn_->setText(QStringLiteral("Show"));
    visibility_btn_->setFocusPolicy(Qt::NoFocus);
    connect(visibility_btn_, &QToolButton::toggled, this, [this](bool visible) {
        api_key_edit_->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        visibility_btn_->setText(visible ? QStringLiteral("Hide") : QStringLiteral("Show"));
    });

    key_row->addWidget(provider_combo_);
    key_row->addWidget(api_key_edit_, 1);
    key_row->addWidget(visibility_btn_);
    ai_lay->addLayout(key_row);

    provider_link_label_ = new QLabel(ai_card);
    provider_link_label_->setObjectName(QStringLiteral("onboardingProviderLinkLabel"));
    provider_link_label_->setWordWrap(true);
    provider_link_label_->setTextFormat(Qt::RichText);
    provider_link_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    provider_link_label_->setOpenExternalLinks(true);
    ai_lay->addWidget(provider_link_label_);

    optional_keys_label_ = new QLabel(ai_card);
    optional_keys_label_->setObjectName(QStringLiteral("onboardingOptionalKeysLabel"));
    optional_keys_label_->setWordWrap(true);
    optional_keys_label_->setTextFormat(Qt::RichText);
    optional_keys_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    optional_keys_label_->setOpenExternalLinks(true);
    ai_lay->addWidget(optional_keys_label_);

    lay->addWidget(ai_card);
    lay->addStretch(1);

    return page;
}

QWidget* OnboardingDialog::build_ready_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 12, 0, 0);
    lay->setSpacing(12);

    auto* badge_row = new QHBoxLayout();
    badge_row->addStretch(1);
    ready_badge_ = new CheckBadgeWidget(page);
    badge_row->addWidget(ready_badge_);
    badge_row->addStretch(1);
    lay->addLayout(badge_row);

    auto* heading = new QLabel(QStringLiteral("You're all set!"), page);
    heading->setObjectName(QStringLiteral("sectionHeading"));
    heading->setAlignment(Qt::AlignCenter);
    QFont hf = heading->font();
    hf.setPointSizeF(hf.pointSizeF() + 4.0);
    heading->setFont(hf);
    lay->addWidget(heading);

    ready_summary_label_ = new QLabel(page);
    ready_summary_label_->setObjectName(QStringLiteral("onboardingReadySummary"));
    ready_summary_label_->setAlignment(Qt::AlignCenter);
    ready_summary_label_->setWordWrap(true);
    lay->addWidget(ready_summary_label_);

    auto* thumbs_row = new QHBoxLayout();
    thumbs_row->setSpacing(10);
    for (int i = 0; i < 3; ++i) {
        auto* thumb = new QLabel(page);
        thumb->setFixedHeight(112);
        thumb->setMinimumWidth(180);
        thumb->setAlignment(Qt::AlignCenter);
        ready_thumbs_[static_cast<std::size_t>(i)] = thumb;
        thumbs_row->addWidget(thumb, 1);
    }
    lay->addLayout(thumbs_row);
    lay->addStretch(1);

    return page;
}

int OnboardingDialog::current_step() const noexcept {
    return (stack_ != nullptr) ? stack_->currentIndex() : 0;
}

void OnboardingDialog::set_step(int step, bool animate) {
    const int clamped = std::clamp(step, 0, StepCount - 1);
    error_label_->hide();
    stack_->setCurrentIndex(clamped);
    update_preview_banners();
    update_step_ui(animate);
    if (clamped == ReadyStep) {
        update_ready_summary();
        if (animate && ready_badge_ != nullptr) {
            ready_badge_->play();
        }
    }
}

void OnboardingDialog::update_step_ui(bool animate) {
    const int idx = current_step();
    const ThemeTokens& t = ThemeManager::instance().tokens();

    for (int i = 0; i < StepCount; ++i) {
        QPushButton* pill = step_pills_[static_cast<std::size_t>(i)];
        if (pill == nullptr) {
            continue;
        }
        const bool active = (i == idx);
        const bool done = (i < idx);
        pill->setChecked(active);
        const QColor color = active ? t.accent : (done ? t.text_primary : t.text_muted);
        pill->setStyleSheet(
            QStringLiteral("QPushButton { color: %1; font-weight: %2; border: none; "
                           "padding: 4px 8px; background: transparent; }")
                .arg(color.name(), active ? QStringLiteral("600") : QStringLiteral("400")));
    }

    if (progress_bar_ != nullptr) {
        progress_bar_->set_progress(
            static_cast<double>(idx + 1) / static_cast<double>(StepCount), animate);
    }

    const bool can_go_back =
        (idx > 0) || (idx == TourStep && showcase_ != nullptr && showcase_->current_slide() > 0);
    back_btn_->setVisible(can_go_back);
    const bool on_last = (idx == StepCount - 1);
    next_btn_->setVisible(!on_last);
    start_btn_->setVisible(on_last);
    next_btn_->setDefault(!on_last);
    start_btn_->setDefault(on_last);

    if (animate && page_fade_anim_ != nullptr && idx >= 0 && idx < StepCount) {
        page_fade_anim_->stop();
        auto* eff = page_effects_[static_cast<std::size_t>(idx)];
        eff->setEnabled(true);
        eff->setOpacity(0.0);
        page_fade_anim_->setStartValue(0.0);
        page_fade_anim_->setEndValue(1.0);
        page_fade_anim_->start();
    } else if (idx >= 0 && idx < StepCount) {
        auto* eff = page_effects_[static_cast<std::size_t>(idx)];
        eff->setOpacity(1.0);
        eff->setEnabled(false);
    }
}

void OnboardingDialog::update_showcase_caption(int slide_index) {
    const int clamped = std::clamp(slide_index, 0, 2);
    for (int i = 0; i < 3; ++i) {
        if (slide_buttons_[static_cast<std::size_t>(i)] != nullptr) {
            slide_buttons_[static_cast<std::size_t>(i)]->setChecked(i == clamped);
        }
    }
    if (prev_slide_btn_ != nullptr) {
        prev_slide_btn_->setEnabled(clamped > 0);
    }
    if (next_slide_btn_ != nullptr) {
        next_slide_btn_->setEnabled(clamped < 2);
    }
    if (back_btn_ != nullptr && current_step() == TourStep) {
        back_btn_->setVisible(clamped > 0);
    }
    if (showcase_headline_ != nullptr) {
        showcase_headline_->setText(
            QString::fromUtf8(kSlideHeadlines[static_cast<std::size_t>(clamped)]));
    }
    if (showcase_caption_ != nullptr) {
        showcase_caption_->setText(
            QString::fromUtf8(kSlideDescriptions[static_cast<std::size_t>(clamped)]));
    }
}

void OnboardingDialog::update_preview_banners() {
    const bool is_dark = ThemeManager::instance().tokens().is_dark;
    const int content_w = std::max(width() - 40, 740);
    const int thumb_w = std::max((content_w - 20) / 3, 200);
    apply_cropped_banner(folders_banner_, 0, is_dark, QRectF(0.0, 0.04, 1.0, 0.34), content_w);
    apply_cropped_banner(keys_banner_, 2, is_dark, QRectF(0.0, 0.10, 1.0, 0.62), content_w);
    for (int i = 0; i < 3; ++i) {
        apply_cropped_banner(ready_thumbs_[static_cast<std::size_t>(i)], i, is_dark,
                             QRectF(0.0, 0.0, 1.0, 1.0), thumb_w);
    }
}

void OnboardingDialog::update_ready_summary() {
    if (ready_summary_label_ == nullptr) {
        return;
    }
    const QString lib_dir = library_dir_edit_->text().trimmed();
    const QString inbox_dir = inbox_dir_edit_->text().trimmed();
    const bool has_key = !api_key_edit_->text().trimmed().isEmpty();
    const QString provider = provider_combo_->currentText();
    const QString key_note =
        has_key ? QStringLiteral("%1 API key will be saved securely for Gemini Embedding 2 &amp; AI search.")
                      .arg(provider.toHtmlEscaped())
                : QStringLiteral("No API key entered yet — add a Gemini or OpenRouter key in "
                                 "Settings anytime to enable Gemini Embedding 2 (Topic Map &amp; AI search).");

    ready_summary_label_->setText(
        QStringLiteral("<div style='line-height:160%;'>"
                       "Library: <b>%1</b><br/>Inbox: <b>%2</b><br/>%3"
                       "</div>")
            .arg(lib_dir.toHtmlEscaped(), inbox_dir.toHtmlEscaped(), key_note));
}

void OnboardingDialog::load_existing_config() {
    QString library_dir = QString::fromLatin1(kDefaultLibraryDir);
    QString inbox_dir = QString::fromLatin1(kDefaultInboxDir);
    bool watch_inbox = true;

    QFile f(QString::fromStdString(config_path_.string()));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("library_dir"))) {
                library_dir = obj.value(QStringLiteral("library_dir")).toString(library_dir);
            }
            if (obj.contains(QStringLiteral("inbox_dir"))) {
                inbox_dir = obj.value(QStringLiteral("inbox_dir")).toString(inbox_dir);
            }
            if (obj.contains(QStringLiteral("watch_inbox"))) {
                watch_inbox = obj.value(QStringLiteral("watch_inbox")).toBool(watch_inbox);
            }
        }
    }

    library_dir_edit_->setText(library_dir);
    inbox_dir_edit_->setText(inbox_dir);
    watch_inbox_check_->setChecked(watch_inbox);
}

void OnboardingDialog::update_provider_link() {
    if (provider_link_label_ == nullptr || provider_combo_ == nullptr) {
        return;
    }
    const QString link_color = ThemeManager::instance().tokens().link.name();
    const bool is_openrouter =
        provider_combo_->currentData().toInt() == static_cast<int>(ApiService::OpenRouter);
    if (is_openrouter) {
        provider_link_label_->setText(
            QStringLiteral("Single key for LLM &amp; <b>Gemini Embedding 2</b>. "
                           "<a href=\"https://openrouter.ai/keys\" style=\"color:%1; "
                           "text-decoration:underline;\">Get an OpenRouter API key ↗</a>")
                .arg(link_color));
    } else {
        provider_link_label_->setText(
            QStringLiteral("Powers <b>Gemini Embedding 2</b>, AI Search &amp; DOI lookup fallback. "
                           "<a href=\"https://aistudio.google.com/api-keys\" style=\"color:%1; "
                           "text-decoration:underline;\">Get a Gemini API key ↗</a>")
                .arg(link_color));
    }
}

void OnboardingDialog::update_optional_keys_note() {
    if (optional_keys_label_ == nullptr) {
        return;
    }
    const QString link_color = ThemeManager::instance().tokens().link.name();
    optional_keys_label_->setText(
        QStringLiteral("Optional higher-quota keys in Settings: "
                       "<a href=\"https://openalex.org/settings/api\" style=\"color:%1; "
                       "text-decoration:underline;\">OpenAlex ↗</a> · "
                       "<a href=\"https://www.semanticscholar.org/product/api\" style=\"color:%1; "
                       "text-decoration:underline;\">Semantic Scholar ↗</a>")
            .arg(link_color));
}

void OnboardingDialog::on_primary_clicked() {
    const int idx = current_step();
    if (idx == TourStep && showcase_ != nullptr && showcase_->current_slide() < 2) {
        showcase_->set_slide(showcase_->current_slide() + 1, true);
        return;
    }
    if (idx == FoldersStep) {
        if (library_dir_edit_->text().trimmed().isEmpty() ||
            inbox_dir_edit_->text().trimmed().isEmpty()) {
            error_label_->setText(
                QStringLiteral("Library folder and Inbox folder cannot be empty."));
            error_label_->show();
            return;
        }
    }
    if (idx < StepCount - 1) {
        set_step(idx + 1, true);
        return;
    }
    if (save_configuration()) {
        accept();
    }
}

bool OnboardingDialog::save_configuration() {
    error_label_->hide();

    const QString lib_dir = library_dir_edit_->text().trimmed();
    const QString inbox_dir = inbox_dir_edit_->text().trimmed();
    if (lib_dir.isEmpty() || inbox_dir.isEmpty()) {
        error_label_->setText(QStringLiteral("Library folder and Inbox folder cannot be empty."));
        error_label_->show();
        return false;
    }

    // Preserve any existing config fields when updating ~/.mouse/config.json.
    QJsonObject obj;
    QFile read_file(QString::fromStdString(config_path_.string()));
    if (read_file.open(QIODevice::ReadOnly)) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(read_file.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            obj = doc.object();
        }
        read_file.close();
    }

    obj.insert(QStringLiteral("library_dir"), lib_dir);
    obj.insert(QStringLiteral("inbox_dir"), inbox_dir);
    if (!obj.contains(QStringLiteral("filename_template"))) {
        obj.insert(QStringLiteral("filename_template"), QString::fromLatin1(kDefaultTemplate));
    }
    if (!obj.contains(QStringLiteral("auto_enrich"))) {
        obj.insert(QStringLiteral("auto_enrich"), true);
    }
    if (!obj.contains(QStringLiteral("auto_embed"))) {
        obj.insert(QStringLiteral("auto_embed"), false);
    }
    obj.insert(QStringLiteral("watch_inbox"), watch_inbox_check_->isChecked());

    std::error_code ec;
    std::filesystem::create_directories(config_path_.parent_path(), ec);
    if (ec) {
        error_label_->setText(QStringLiteral("Could not create config directory: %1")
                                  .arg(QString::fromStdString(ec.message())));
        error_label_->show();
        return false;
    }

    QFile write_file(QString::fromStdString(config_path_.string()));
    if (!write_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        error_label_->setText(QStringLiteral("Could not write %1: %2")
                                  .arg(QString::fromStdString(config_path_.string()),
                                       write_file.errorString()));
        error_label_->show();
        return false;
    }
    write_file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    write_file.write("\n");
    write_file.close();

    QDir().mkpath(expand_tilde_qstring(lib_dir));
    QDir().mkpath(expand_tilde_qstring(inbox_dir));

    const QString key_val = api_key_edit_->text().trimmed();
    if (!key_val.isEmpty()) {
        const auto service = static_cast<ApiService>(provider_combo_->currentData().toInt());
        const bool make_active =
            SecretStore::list_stored_keys(service, nullptr, allow_keyring_).empty();
        const auto res =
            SecretStore::add_api_key(service, key_val, QStringLiteral("Default"), make_active,
                                     allow_keyring_);
        if (!res) {
            error_label_->setText(QStringLiteral("Saved folders, but failed to store API key: %1")
                                      .arg(res.error()));
            error_label_->show();
            return false;
        }
    }

    return true;
}

}  // namespace mouse

#include "onboarding_dialog.moc"
