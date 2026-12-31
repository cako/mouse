#include "paper_details_widget.hpp"
#include "crossref.hpp"
#include "icons.hpp"
#include "settings.hpp"
#include "theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QLayoutItem>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cstddef>

namespace mouse {

namespace {

[[nodiscard]] QString expand_home_path(const QString& raw_path) {
    if (raw_path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + raw_path.mid(1);
    }
    return raw_path;
}

[[nodiscard]] QString format_doc_type(const QString& raw_type) {
    QString out = raw_type;
    out.replace(QLatin1Char('_'), QLatin1Char(' '));
    out.replace(QLatin1Char('-'), QLatin1Char(' '));
    out = out.simplified().toLower();
    if (out.isEmpty()) {
        return QStringLiteral("Document");
    }
    bool start_of_word = true;
    for (QChar& ch : out) {
        if (ch.isSpace()) {
            start_of_word = true;
        } else if (start_of_word) {
            ch = ch.toUpper();
            start_of_word = false;
        }
    }
    return out;
}

[[nodiscard]] QString format_file_size(std::int64_t bytes) {
    if (bytes <= 0) {
        return {};
    }
    if (bytes >= 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / 1048576.0, 0, 'f', 2);
    }
    return QStringLiteral("%1 KB").arg(std::max<std::int64_t>(1, bytes / 1024));
}

[[nodiscard]] QLabel* make_value_label(QWidget* parent,
                                       bool clickable_links = false,
                                       bool external_links = false) {
    auto* lbl = new QLabel(parent);
    lbl->setObjectName(QStringLiteral("detailsValueLabel"));
    lbl->setWordWrap(true);
    lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    lbl->setMinimumWidth(0);
    lbl->setTextInteractionFlags((clickable_links || external_links)
                                     ? Qt::TextBrowserInteraction
                                     : Qt::TextSelectableByMouse);
    lbl->setOpenExternalLinks(external_links);
    return lbl;
}

[[nodiscard]] QWidget* make_editable_row(QWidget* parent,
                                         QLabel* val_label,
                                         QLineEdit*& out_edit,
                                         const QString& placeholder) {
    auto* row = new QWidget(parent);
    row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    out_edit = new QLineEdit(row);
    out_edit->setPlaceholderText(placeholder);
    out_edit->hide();

    lay->addWidget(val_label, 1);
    lay->addWidget(out_edit, 1);
    return row;
}

[[nodiscard]] QString strip_matching_braces(const QString& s) {
    if (s.size() < 2 || !s.startsWith(QLatin1Char('{')) || !s.endsWith(QLatin1Char('}'))) {
        return s;
    }
    int depth = 0;
    for (qsizetype i = 0; i < s.size(); ++i) {
        if (s[i] == QLatin1Char('{')) {
            ++depth;
        } else if (s[i] == QLatin1Char('}')) {
            --depth;
            if (depth == 0 && i < s.size() - 1) {
                return s;
            }
        }
    }
    return depth == 0 ? s.mid(1, s.size() - 2).simplified() : s;
}

[[nodiscard]] qsizetype index_of_outside_braces(const QString& s, QChar target) {
    int depth = 0;
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar ch = s[i];
        if (ch == QLatin1Char('{')) {
            ++depth;
        } else if (ch == QLatin1Char('}') && depth > 0) {
            --depth;
        } else if (ch == target && depth == 0) {
            return i;
        }
    }
    return -1;
}

[[nodiscard]] QStringList split_outside_braces(const QString& s, QChar sep) {
    QStringList out;
    int depth = 0;
    qsizetype start = 0;
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar ch = s[i];
        if (ch == QLatin1Char('{')) {
            ++depth;
        } else if (ch == QLatin1Char('}') && depth > 0) {
            --depth;
        } else if (ch == sep && depth == 0) {
            const QString part = s.mid(start, i - start).simplified();
            if (!part.isEmpty()) {
                out.append(part);
            }
            start = i + 1;
        }
    }
    const QString tail = s.mid(start).simplified();
    if (!tail.isEmpty()) {
        out.append(tail);
    }
    return out;
}

[[nodiscard]] QString join_authors_for_edit(const PaperDetails& details) {
    return PaperDetailsWidget::format_authors_for_edit(details);
}

[[nodiscard]] QString join_keywords_for_edit(const PaperDetails& details) {
    if (!details.keyword_list.empty()) {
        QStringList parts;
        parts.reserve(static_cast<qsizetype>(details.keyword_list.size()));
        for (const QString& kw : details.keyword_list) {
            const QString c = kw.trimmed();
            if (!c.isEmpty()) {
                parts.append(c);
            }
        }
        return parts.join(QStringLiteral(", "));
    }
    return details.keywords.trimmed();
}

[[nodiscard]] std::vector<QString> parse_keywords_text(const QString& raw) {
    std::vector<QString> out;
    static const QRegularExpression sep_re(QStringLiteral("[,;]"));
    const QStringList parts = raw.split(sep_re, Qt::SkipEmptyParts);
    for (const QString& p : parts) {
        const QString clean = p.simplified();
        if (!clean.isEmpty()) {
            out.push_back(clean);
        }
    }
    return out;
}

[[nodiscard]] AuthorName split_single_author_name(const QString& token, bool allow_comma_last_first) {
    const QString clean = token.simplified();
    if (clean.isEmpty()) {
        return {};
    }
    if (allow_comma_last_first) {
        const qsizetype comma = index_of_outside_braces(clean, QLatin1Char(','));
        if (comma >= 0) {
            const QString last = strip_matching_braces(clean.left(comma).simplified());
            const QString first = strip_matching_braces(clean.mid(comma + 1).simplified());
            if (!last.isEmpty() || !first.isEmpty()) {
                return AuthorName{first, last};
            }
        }
    }
    // Support BibTeX-style braced last names, e.g. "Carlos Alberto {da Costa Filho}"
    // or "{da Costa Filho}".
    if (clean.endsWith(QLatin1Char('}'))) {
        int depth = 0;
        qsizetype open_idx = -1;
        for (qsizetype i = clean.size() - 1; i >= 0; --i) {
            const QChar ch = clean[i];
            if (ch == QLatin1Char('}')) {
                ++depth;
            } else if (ch == QLatin1Char('{')) {
                --depth;
                if (depth == 0) {
                    open_idx = i;
                    break;
                }
            }
        }
        if (open_idx >= 0) {
            const QString first = strip_matching_braces(clean.left(open_idx).simplified());
            const QString last =
                clean.mid(open_idx + 1, clean.size() - open_idx - 2).simplified();
            if (!last.isEmpty() || !first.isEmpty()) {
                return AuthorName{first, last};
            }
        }
    }
    const qsizetype sp = clean.lastIndexOf(QLatin1Char(' '));
    if (sp > 0) {
        return AuthorName{strip_matching_braces(clean.left(sp).simplified()),
                          strip_matching_braces(clean.mid(sp + 1).simplified())};
    }
    return AuthorName{{}, strip_matching_braces(clean)};
}

class FlowLayout final : public QLayout {
public:
    explicit FlowLayout(int spacing = 6) {
        setContentsMargins(0, 0, 0, 0);
        setSpacing(spacing);
    }
    ~FlowLayout() override {
        while (QLayoutItem* item = takeAt(0)) {
            delete item;
        }
    }

    void addItem(QLayoutItem* item) override { items_.append(item); }
    int count() const override { return static_cast<int>(items_.size()); }
    QLayoutItem* itemAt(int index) const override {
        return (index >= 0 && index < items_.size()) ? items_.at(index) : nullptr;
    }
    QLayoutItem* takeAt(int index) override {
        if (index >= 0 && index < items_.size()) {
            return items_.takeAt(index);
        }
        return nullptr;
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override {
        return do_layout(QRect(0, 0, width, 0), true);
    }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        do_layout(rect, false);
    }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override {
        QSize sz;
        for (const QLayoutItem* item : items_) {
            sz = sz.expandedTo(item->minimumSize());
        }
        const QMargins m = contentsMargins();
        sz += QSize(m.left() + m.right(), m.top() + m.bottom());
        return sz;
    }

private:
    int do_layout(const QRect& rect, bool test_only) const {
        const QMargins m = contentsMargins();
        const QRect eff = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int x = eff.x();
        int y = eff.y();
        int line_h = 0;
        const int sp = spacing();

        for (QLayoutItem* item : items_) {
            const QSize item_sz = item->sizeHint();
            int next_x = x + item_sz.width();
            if (next_x > eff.right() + 1 && line_h > 0) {
                x = eff.x();
                y += line_h + sp;
                next_x = x + item_sz.width();
                line_h = 0;
            }
            if (!test_only) {
                item->setGeometry(QRect(QPoint(x, y), item_sz));
            }
            x = next_x + sp;
            line_h = std::max(line_h, item_sz.height());
        }
        return y + line_h - rect.y() + m.bottom();
    }

    QList<QLayoutItem*> items_;
};

[[nodiscard]] QString styled_link_html(const QString& href, const QString& display_text) {
    const QString link_hex = ThemeManager::instance().tokens().link.name();
    return QStringLiteral("<a href=\"%1\" style=\"color:%2; text-decoration:none;\">%3</a>")
        .arg(href.toHtmlEscaped(), link_hex, display_text.toHtmlEscaped());
}

[[nodiscard]] QString build_clickable_authors_html(const PaperDetails& details) {
    if (details.authors.empty()) {
        return details.full_authors.toHtmlEscaped();
    }
    QStringList links;
    links.reserve(static_cast<qsizetype>(details.authors.size()));
    for (const AuthorName& a : details.authors) {
        const QString display = a.display_name();
        if (display.isEmpty()) {
            continue;
        }
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(display));
        links.append(styled_link_html(QStringLiteral("mouse-author:%1").arg(encoded), display));
    }
    QString html = links.join(QStringLiteral(", "));
    if (details.has_et_al && !html.isEmpty()) {
        html.append(QStringLiteral(" et al."));
    }
    return html;
}

[[nodiscard]] QString build_clickable_keywords_html(const PaperDetails& details) {
    if (details.keyword_list.empty()) {
        return details.keywords.trimmed().toHtmlEscaped();
    }
    QStringList links;
    links.reserve(static_cast<qsizetype>(details.keyword_list.size()));
    for (const QString& kw : details.keyword_list) {
        const QString clean = kw.trimmed();
        if (clean.isEmpty()) {
            continue;
        }
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(clean));
        links.append(styled_link_html(QStringLiteral("mouse-keyword:%1").arg(encoded), clean));
    }
    return links.join(QStringLiteral(", "));
}

struct ScopeFlagGuard {
    bool& flag;
    explicit ScopeFlagGuard(bool& f) noexcept : flag(f) { flag = true; }
    ~ScopeFlagGuard() { flag = false; }
};

void invalidate_layout_tree(QLayout* lay) {
    if (lay == nullptr) {
        return;
    }
    for (int i = 0; i < lay->count(); ++i) {
        if (QLayoutItem* item = lay->itemAt(i)) {
            if (QLayout* child_lay = item->layout()) {
                invalidate_layout_tree(child_lay);
            } else if (QWidget* w = item->widget()) {
                if (w->layout() != nullptr) {
                    invalidate_layout_tree(w->layout());
                }
            }
        }
    }
    lay->invalidate();
}

}  // namespace

QString PaperDetailsWidget::format_authors_for_edit(const PaperDetails& details) {
    QString out;
    if (!details.authors.empty()) {
        QStringList parts;
        parts.reserve(static_cast<qsizetype>(details.authors.size()));
        for (const AuthorName& a : details.authors) {
            QString first = a.first_name.trimmed();
            QString last = a.last_name.trimmed();
            if (first.isEmpty() && last.isEmpty()) {
                continue;
            }
            const bool last_needs_braces = last.contains(QLatin1Char(' ')) ||
                                           last.contains(QLatin1Char(',')) ||
                                           last.contains(QLatin1Char(';'));
            if (last_needs_braces && strip_matching_braces(last) == last) {
                last = QStringLiteral("{%1}").arg(last);
            }
            const bool first_needs_braces =
                first.contains(QLatin1Char(',')) || first.contains(QLatin1Char(';'));
            if (first_needs_braces && strip_matching_braces(first) == first) {
                first = QStringLiteral("{%1}").arg(first);
            }
            if (!first.isEmpty() && !last.isEmpty()) {
                parts.append(first + QLatin1Char(' ') + last);
            } else {
                parts.append(!last.isEmpty() ? last : first);
            }
        }
        out = parts.join(QStringLiteral(", "));
    } else {
        out = details.full_authors.trimmed();
    }
    if (details.has_et_al && !out.isEmpty() &&
        !out.endsWith(QStringLiteral("et al."), Qt::CaseInsensitive)) {
        out.append(QStringLiteral(" et al."));
    }
    return out;
}

std::vector<AuthorName> PaperDetailsWidget::parse_authors_text(const QString& raw,
                                                                 bool& has_et_al_out) {
    has_et_al_out = false;
    QString text = raw.simplified();
    static const QRegularExpression et_al_re(
        QStringLiteral("(?:,\\s*|\\s+)et\\s+al\\.?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = et_al_re.match(text);
    if (match.hasMatch()) {
        has_et_al_out = true;
        text.chop(match.capturedLength());
        text = text.simplified();
    }
    if (text.isEmpty()) {
        return {};
    }

    const bool has_semicolon = index_of_outside_braces(text, QLatin1Char(';')) >= 0;
    const QStringList parts =
        split_outside_braces(text, has_semicolon ? QLatin1Char(';') : QLatin1Char(','));
    std::vector<AuthorName> out;
    out.reserve(static_cast<std::size_t>(parts.size()));
    for (const QString& part : parts) {
        AuthorName parsed = split_single_author_name(part, has_semicolon);
        if (!parsed.display_name().isEmpty()) {
            out.push_back(std::move(parsed));
        }
    }
    return out;
}

std::optional<int> PaperDetailsWidget::extract_year(const QString& raw_date) {
    const QString trimmed = raw_date.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    // Direct numeric year (supports historical 1–4 digit CE years like 984).
    static const QRegularExpression bare_year_re(QStringLiteral("^(\\d{1,4})$"));
    if (const auto m = bare_year_re.match(trimmed); m.hasMatch()) {
        bool ok = false;
        const int yr = m.captured(1).toInt(&ok);
        return (ok && yr >= 1 && yr <= 2199) ? std::optional<int>(yr) : std::nullopt;
    }
    // ISO-like date prefix (e.g. "0984-01-01", "984-01-01", "2024-05-15").
    static const QRegularExpression iso_year_re(QStringLiteral("^(\\d{1,4})-\\d{1,2}"));
    if (const auto m = iso_year_re.match(trimmed); m.hasMatch()) {
        bool ok = false;
        const int yr = m.captured(1).toInt(&ok);
        if (ok && yr >= 1 && yr <= 2199) {
            return yr;
        }
    }
    // Fallback: 4-digit year anywhere in the string (e.g. "May 2024", "1450").
    static const QRegularExpression year_re(QStringLiteral("\\b(\\d{4})\\b"));
    const auto match = year_re.match(trimmed);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    bool ok = false;
    const int yr = match.captured(1).toInt(&ok);
    return (ok && yr >= 1 && yr <= 2199) ? std::optional<int>(yr) : std::nullopt;
}

PaperDetailsWidget::PaperDetailsWidget(QWidget* parent) : QScrollArea(parent) {
    setWidgetResizable(false);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    reflow_timer_ = new QTimer(this);
    reflow_timer_->setSingleShot(true);
    reflow_timer_->setInterval(180);
    connect(reflow_timer_, &QTimer::timeout, this, [this]() {
        if (pending_width_reflow_ || content_dirty_ ||
            (viewport() != nullptr && viewport()->width() != laid_out_width_)) {
            pending_width_reflow_ = false;
            sync_content_geometry(false);
        }
    });

    content_widget_ = new QWidget(this);
    content_widget_->setObjectName(QStringLiteral("detailsScrollContent"));
    content_widget_->setMinimumWidth(0);
    auto* root = new QVBoxLayout(content_widget_);
    root->setContentsMargins(16, 14, 16, 16);
    root->setSpacing(12);

    empty_label_ = new QLabel(QStringLiteral("Select a document to view details."), content_widget_);
    empty_label_->setObjectName(QStringLiteral("detailsEmptyLabel"));
    empty_label_->setAlignment(Qt::AlignCenter);
    root->addWidget(empty_label_);

    details_body_ = new QWidget(content_widget_);
    details_body_->setObjectName(QStringLiteral("detailsBody"));
    details_body_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* body = new QVBoxLayout(details_body_);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(12);

    auto* header_row = new QHBoxLayout();
    header_row->setContentsMargins(0, 0, 0, 0);
    header_row->setSpacing(6);

    type_label_ = new QLabel(details_body_);
    type_label_->setObjectName(QStringLiteral("docTypeBadge"));

    doc_type_combo_ = new QComboBox(details_body_);
    doc_type_combo_->setObjectName(QStringLiteral("detailsCombo"));
    doc_type_combo_->setEditable(false);
    const std::array<const char*, 11> kDocTypes{{
        "journal_article",
        "conference_proceedings",
        "conference_paper",
        "preprint",
        "book",
        "book_chapter",
        "thesis",
        "report",
        "presentation",
        "class_notes",
        "document",
    }};
    for (const char* raw_type : kDocTypes) {
        const QString key = QString::fromLatin1(raw_type);
        doc_type_combo_->addItem(format_doc_type(key), key);
    }
    doc_type_combo_->hide();

    status_badge_label_ = new QLabel(details_body_);
    status_badge_label_->setObjectName(QStringLiteral("detailsPendingBadge"));
    status_badge_label_->hide();

    mark_resolved_btn_ = new QPushButton(QStringLiteral("Mark Resolved"), details_body_);
    mark_resolved_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    mark_resolved_btn_->setFocusPolicy(Qt::NoFocus);
    mark_resolved_btn_->setToolTip(
        QStringLiteral("Mark this document's metadata as resolved (Enriched)"));
    mark_resolved_btn_->hide();
    connect(mark_resolved_btn_, &QPushButton::clicked, this, [this]() {
        if (current_details_.has_value()) {
            emit mark_resolved_requested(current_details_->id);
        }
    });

    edit_lock_btn_ = new QToolButton(details_body_);
    edit_lock_btn_->setObjectName(QStringLiteral("iconButton"));
    edit_lock_btn_->setProperty("role", QStringLiteral("editLock"));
    edit_lock_btn_->setCheckable(true);
    edit_lock_btn_->setFocusPolicy(Qt::NoFocus);
    edit_lock_btn_->setAutoRaise(false);
    edit_lock_btn_->setIconSize(QSize(14, 14));
    edit_lock_btn_->setFixedSize(26, 26);
    edit_lock_btn_->setToolTip(QStringLiteral("Unlock all metadata fields to edit"));

    family_btn_ = new QPushButton(QStringLiteral("Family Tree"), details_body_);
    family_btn_->setObjectName(QStringLiteral("secondaryButton"));
    family_btn_->setFocusPolicy(Qt::NoFocus);
    family_btn_->setToolTip(QStringLiteral("See the papers this one builds on, and those that build on it"));
    connect(family_btn_, &QPushButton::clicked, this, [this]() {
        if (current_details_.has_value()) {
            emit family_tree_requested(current_details_->id);
        }
    });

    cite_btn_ = new QPushButton(QStringLiteral("Cite"), details_body_);
    cite_btn_->setObjectName(QStringLiteral("secondaryButton"));
    cite_btn_->setIconSize(QSize(14, 14));
    cite_btn_->setFocusPolicy(Qt::NoFocus);

    auto* cite_menu = new QMenu(cite_btn_);
    QAction* bib_act = cite_menu->addAction(QStringLiteral("Copy BibTeX (Ctrl+Shift+C)"));
    QAction* apa_act = cite_menu->addAction(QStringLiteral("Copy APA"));
    QAction* ieee_act = cite_menu->addAction(QStringLiteral("Copy IEEE"));
    cite_btn_->setMenu(cite_menu);
    cite_btn_->setProperty("hasMenu", true);
    cite_btn_->setToolTip(QStringLiteral("Copy formatted citation (BibTeX, APA, IEEE)"));

    connect(bib_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::BibTeX); });
    connect(apa_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::Apa); });
    connect(ieee_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::Ieee); });

    header_row->addWidget(type_label_, 0, Qt::AlignVCenter);
    header_row->addWidget(doc_type_combo_, 0, Qt::AlignVCenter);
    header_row->addStretch(1);
    header_row->addWidget(edit_lock_btn_, 0, Qt::AlignVCenter);
    header_row->addWidget(family_btn_, 0, Qt::AlignVCenter);
    header_row->addWidget(cite_btn_, 0, Qt::AlignVCenter);
    body->addLayout(header_row);

    // Own row: the header has no room left for these two. Takes no space while they are hidden.
    auto* status_row = new QHBoxLayout();
    status_row->setSpacing(6);
    status_row->addWidget(status_badge_label_, 0, Qt::AlignVCenter);
    status_row->addWidget(mark_resolved_btn_, 0, Qt::AlignVCenter);
    status_row->addStretch(1);
    body->addLayout(status_row);

    title_label_ = make_value_label(details_body_);
    title_label_->setObjectName(QStringLiteral("detailsTitleLabel"));
    body->addWidget(title_label_);

    title_edit_ = new QLineEdit(details_body_);
    title_edit_->setPlaceholderText(QStringLiteral("Document title"));
    title_edit_->hide();
    body->addWidget(title_edit_);

    edit_actions_bar_ = new QWidget(details_body_);
    auto* actions_lay = new QHBoxLayout(edit_actions_bar_);
    actions_lay->setContentsMargins(0, 0, 0, 0);
    actions_lay->setSpacing(6);
    save_edit_btn_ = new QPushButton(QStringLiteral("Save Changes"), edit_actions_bar_);
    save_edit_btn_->setObjectName(QStringLiteral("saveEditButton"));
    save_edit_btn_->setToolTip(QStringLiteral("Save metadata changes (Ctrl+S)"));
    cancel_edit_btn_ = new QPushButton(QStringLiteral("Cancel"), edit_actions_bar_);
    cancel_edit_btn_->setObjectName(QStringLiteral("ghostButton"));
    cancel_edit_btn_->setToolTip(QStringLiteral("Discard edits and re-lock"));
    actions_lay->addWidget(save_edit_btn_);
    actions_lay->addWidget(cancel_edit_btn_);
    actions_lay->addStretch(1);
    edit_actions_bar_->hide();
    body->addWidget(edit_actions_bar_);

    meta_card_ = new QFrame(details_body_);
    meta_card_->setObjectName(QStringLiteral("inspectorCard"));
    meta_card_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    form_layout_ = new QFormLayout(meta_card_);
    form_layout_->setContentsMargins(12, 10, 12, 10);
    form_layout_->setHorizontalSpacing(12);
    form_layout_->setVerticalSpacing(6);
    form_layout_->setLabelAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->setRowWrapPolicy(QFormLayout::DontWrapRows);
    form_layout_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    authors_val_ = make_value_label(meta_card_, true, false);
    authors_row_widget_ = make_editable_row(
        meta_card_, authors_val_, authors_edit_,
        QStringLiteral("First Last, First Last (or Last, First; ...)"));

    venue_val_ = make_value_label(meta_card_);
    venue_row_widget_ = make_editable_row(
        meta_card_, venue_val_, venue_edit_, QStringLiteral("Journal or conference name"));

    venue_short_edit_ = new QLineEdit(meta_card_);
    venue_short_edit_->setPlaceholderText(QStringLiteral("Abbreviation (e.g. GEOPHYSICS)"));
    venue_short_edit_->hide();

    date_val_ = make_value_label(meta_card_);
    date_row_widget_ = make_editable_row(
        meta_card_, date_val_, date_edit_, QStringLiteral("YYYY or YYYY-MM-DD"));

    publisher_val_ = make_value_label(meta_card_);
    publisher_row_widget_ = make_editable_row(
        meta_card_, publisher_val_, publisher_edit_, QStringLiteral("Publisher"));

    doi_row_widget_ = new QWidget(meta_card_);
    doi_row_widget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* doi_row_layout = new QHBoxLayout(doi_row_widget_);
    doi_row_layout->setContentsMargins(0, 0, 0, 0);
    doi_row_layout->setSpacing(4);

    doi_val_ = make_value_label(doi_row_widget_, true, true);

    doi_edit_ = new QLineEdit(doi_row_widget_);
    doi_edit_->setPlaceholderText(QStringLiteral("10.xxxx/..."));
    doi_edit_->hide();

    doi_search_btn_ = new QToolButton(doi_row_widget_);
    doi_search_btn_->setObjectName(QStringLiteral("iconButton"));
    doi_search_btn_->setProperty("role", QStringLiteral("doiSearch"));
    doi_search_btn_->setFocusPolicy(Qt::NoFocus);
    doi_search_btn_->setAutoRaise(false);
    doi_search_btn_->setIconSize(QSize(14, 14));
    doi_search_btn_->setFixedSize(26, 26);
    doi_search_btn_->setToolTip(QStringLiteral(
        "Search CrossRef / OpenAlex / DataCite with this DOI & preview metadata update"));

    doi_row_layout->addWidget(doi_val_, 1);
    doi_row_layout->addWidget(doi_edit_, 1);
    doi_row_layout->addWidget(doi_search_btn_);

    arxiv_row_widget_ = new QWidget(meta_card_);
    arxiv_row_widget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* arxiv_row_layout = new QHBoxLayout(arxiv_row_widget_);
    arxiv_row_layout->setContentsMargins(0, 0, 0, 0);
    arxiv_row_layout->setSpacing(4);

    arxiv_val_ = make_value_label(arxiv_row_widget_, true, true);

    arxiv_edit_ = new QLineEdit(arxiv_row_widget_);
    arxiv_edit_->setPlaceholderText(QStringLiteral("e.g. 2401.12345"));
    arxiv_edit_->hide();

    arxiv_search_btn_ = new QToolButton(arxiv_row_widget_);
    arxiv_search_btn_->setObjectName(QStringLiteral("iconButton"));
    arxiv_search_btn_->setProperty("role", QStringLiteral("arxivSearch"));
    arxiv_search_btn_->setFocusPolicy(Qt::NoFocus);
    arxiv_search_btn_->setAutoRaise(false);
    arxiv_search_btn_->setIconSize(QSize(14, 14));
    arxiv_search_btn_->setFixedSize(26, 26);
    arxiv_search_btn_->setToolTip(
        QStringLiteral("Search arXiv API with this ID & preview metadata update"));

    arxiv_row_layout->addWidget(arxiv_val_, 1);
    arxiv_row_layout->addWidget(arxiv_edit_, 1);
    arxiv_row_layout->addWidget(arxiv_search_btn_);

    isbn_row_widget_ = new QWidget(meta_card_);
    isbn_row_widget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* isbn_row_layout = new QHBoxLayout(isbn_row_widget_);
    isbn_row_layout->setContentsMargins(0, 0, 0, 0);
    isbn_row_layout->setSpacing(4);

    isbn_val_ = make_value_label(isbn_row_widget_, true, false);

    isbn_edit_ = new QLineEdit(isbn_row_widget_);
    isbn_edit_->setPlaceholderText(QStringLiteral("e.g. 978-0-387-33646-6"));
    isbn_edit_->hide();

    isbn_search_btn_ = new QToolButton(isbn_row_widget_);
    isbn_search_btn_->setObjectName(QStringLiteral("iconButton"));
    isbn_search_btn_->setProperty("role", QStringLiteral("isbnSearch"));
    isbn_search_btn_->setFocusPolicy(Qt::NoFocus);
    isbn_search_btn_->setAutoRaise(false);
    isbn_search_btn_->setIconSize(QSize(14, 14));
    isbn_search_btn_->setFixedSize(26, 26);
    isbn_search_btn_->setToolTip(
        QStringLiteral("Search CrossRef / Open Library / Google Books with this ISBN"));

    isbn_row_layout->addWidget(isbn_val_, 1);
    isbn_row_layout->addWidget(isbn_edit_, 1);
    isbn_row_layout->addWidget(isbn_search_btn_);

    keywords_val_ = make_value_label(meta_card_, true, false);
    keywords_row_widget_ = make_editable_row(
        meta_card_, keywords_val_, keywords_edit_, QStringLiteral("comma-separated keywords"));

    file_row_widget_ = new QWidget(meta_card_);
    file_row_widget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto* file_row_layout = new QHBoxLayout(file_row_widget_);
    file_row_layout->setContentsMargins(0, 0, 0, 0);
    file_row_layout->setSpacing(4);

    file_val_ = make_value_label(file_row_widget_);

    reveal_btn_ = new QToolButton(file_row_widget_);
    reveal_btn_->setObjectName(QStringLiteral("iconButton"));
    reveal_btn_->setFocusPolicy(Qt::NoFocus);
    reveal_btn_->setAutoRaise(false);
    reveal_btn_->setIconSize(QSize(14, 14));
    reveal_btn_->setFixedSize(26, 26);
    reveal_btn_->setToolTip(QStringLiteral("Reveal containing folder"));

    copy_path_btn_ = new QToolButton(file_row_widget_);
    copy_path_btn_->setObjectName(QStringLiteral("iconButton"));
    copy_path_btn_->setFocusPolicy(Qt::NoFocus);
    copy_path_btn_->setAutoRaise(false);
    copy_path_btn_->setIconSize(QSize(14, 14));
    copy_path_btn_->setFixedSize(26, 26);
    copy_path_btn_->setToolTip(QStringLiteral("Copy file path to clipboard"));

    file_row_layout->addWidget(file_val_, 1);
    file_row_layout->addWidget(reveal_btn_);
    file_row_layout->addWidget(copy_path_btn_);

    add_meta_row(QStringLiteral("Authors"), authors_row_widget_);
    add_meta_row(QStringLiteral("Venue"), venue_row_widget_);
    add_meta_row(QStringLiteral("Short Venue"), venue_short_edit_);
    form_layout_->setRowVisible(venue_short_edit_, false);
    add_meta_row(QStringLiteral("Year"), date_row_widget_);
    add_meta_row(QStringLiteral("Publisher"), publisher_row_widget_);
    add_meta_row(QStringLiteral("DOI"), doi_row_widget_);
    add_meta_row(QStringLiteral("arXiv"), arxiv_row_widget_);
    add_meta_row(QStringLiteral("ISBN"), isbn_row_widget_);
    add_meta_row(QStringLiteral("Keywords"), keywords_row_widget_);
    add_meta_row(QStringLiteral("File"), file_row_widget_);
    body->addWidget(meta_card_);

    explore_heading_ = new QLabel(QStringLiteral("EXPLORE GRAPH"), details_body_);
    explore_heading_->setObjectName(QStringLiteral("sectionHeading"));
    body->addWidget(explore_heading_);

    auto* relations_row = new FlowLayout(6);

    similar_btn_ = new QPushButton(QStringLiteral("Similar"), details_body_);
    references_btn_ = new QPushButton(QStringLiteral("Refs (0)"), details_body_);
    cited_by_btn_ = new QPushButton(QStringLiteral("Cited By (0)"), details_body_);
    coupling_btn_ = new QPushButton(QStringLiteral("Shared Refs"), details_body_);

    for (QPushButton* b : {similar_btn_, references_btn_, cited_by_btn_, coupling_btn_}) {
        b->setObjectName(QStringLiteral("chipButton"));
        b->setIconSize(QSize(13, 13));
        b->setFocusPolicy(Qt::NoFocus);
    }

    similar_btn_->setToolTip(QStringLiteral("Rank all library documents by similarity"));
    references_btn_->setToolTip(QStringLiteral("Documents in your library cited by this document"));
    cited_by_btn_->setToolTip(QStringLiteral("Documents in your library that cite this document"));
    coupling_btn_->setToolTip(
        QStringLiteral("Find library documents sharing overlapping references (bibliographic coupling)"));

    relations_row->addWidget(similar_btn_);
    relations_row->addWidget(references_btn_);
    relations_row->addWidget(cited_by_btn_);
    relations_row->addWidget(coupling_btn_);
    body->addLayout(relations_row);

    snippets_heading_ = new QLabel(QStringLiteral("SEARCH MATCHES"), details_body_);
    snippets_heading_->setObjectName(QStringLiteral("sectionHeading"));
    snippets_box_ = new QWidget(details_body_);
    snippets_layout_ = new QVBoxLayout(snippets_box_);
    snippets_layout_->setContentsMargins(0, 0, 0, 0);
    snippets_layout_->setSpacing(6);
    snippets_heading_->hide();
    snippets_box_->hide();
    body->addWidget(snippets_heading_);
    body->addWidget(snippets_box_);

    abstract_heading_ = new QLabel(QStringLiteral("ABSTRACT"), details_body_);
    abstract_heading_->setObjectName(QStringLiteral("sectionHeading"));
    abstract_val_ = make_value_label(details_body_);
    abstract_val_->setObjectName(QStringLiteral("detailsAbstractText"));
    abstract_edit_ = new QPlainTextEdit(details_body_);
    abstract_edit_->setObjectName(QStringLiteral("detailsTextEdit"));
    abstract_edit_->setPlaceholderText(QStringLiteral("Abstract text"));
    abstract_edit_->setFixedHeight(110);
    abstract_edit_->hide();
    body->addWidget(abstract_heading_);
    body->addWidget(abstract_val_);
    body->addWidget(abstract_edit_);
    body->addStretch(1);

    root->addWidget(details_body_, 1);
    setWidget(content_widget_);

    connect(authors_val_, &QLabel::linkActivated, this, [this](const QString& link) {
        static constexpr QStringView kPrefix = u"mouse-author:";
        if (link.startsWith(kPrefix)) {
            const QString decoded = QUrl::fromPercentEncoding(link.mid(kPrefix.size()).toUtf8());
            if (!decoded.isEmpty()) {
                emit author_clicked(decoded);
            }
        }
    });
    connect(keywords_val_, &QLabel::linkActivated, this, [this](const QString& link) {
        static constexpr QStringView kPrefix = u"mouse-keyword:";
        if (link.startsWith(kPrefix)) {
            const QString decoded = QUrl::fromPercentEncoding(link.mid(kPrefix.size()).toUtf8());
            if (!decoded.isEmpty()) {
                emit keyword_clicked(decoded);
            }
        }
    });

    connect(edit_lock_btn_, &QToolButton::toggled, this,
            [this](bool checked) { set_edit_unlocked(checked); });
    connect(save_edit_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::emit_save_metadata);
    connect(cancel_edit_btn_, &QPushButton::clicked, this,
            [this]() { set_edit_unlocked(false); });

    auto* save_shortcut = new QShortcut(QKeySequence::Save, details_body_);
    save_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(save_shortcut, &QShortcut::activated, this, [this]() {
        if (is_edit_unlocked()) {
            emit_save_metadata();
        }
    });

    connect(doi_edit_, &QLineEdit::textChanged, this, [this](const QString&) {
        update_doi_controls();
    });
    auto trigger_doi_search = [this]() {
        const QString raw = is_edit_unlocked() ? doi_edit_->text() : saved_doi_;
        const QString norm = normalize_doi(raw);
        if (!is_valid_doi(norm)) {
            emit status_message(QStringLiteral("Enter a valid DOI (10.xxxx/...) to search CrossRef"));
            return;
        }
        emit crossref_search_requested(norm);
    };
    connect(doi_search_btn_, &QToolButton::clicked, this, trigger_doi_search);
    connect(doi_edit_, &QLineEdit::returnPressed, this, trigger_doi_search);

    connect(arxiv_edit_, &QLineEdit::textChanged, this, [this](const QString&) {
        update_arxiv_controls();
    });
    auto trigger_arxiv_search = [this]() {
        const QString raw = is_edit_unlocked() ? arxiv_edit_->text() : saved_arxiv_id_;
        const QString norm = normalize_arxiv_id(raw);
        if (!is_valid_arxiv_id(norm)) {
            emit status_message(
                QStringLiteral("Enter a valid arXiv ID (e.g. 2401.12345) to search arXiv"));
            return;
        }
        emit arxiv_search_requested(norm);
    };
    connect(arxiv_search_btn_, &QToolButton::clicked, this, trigger_arxiv_search);
    connect(arxiv_edit_, &QLineEdit::returnPressed, this, trigger_arxiv_search);

    connect(isbn_edit_, &QLineEdit::textChanged, this, [this](const QString&) {
        update_isbn_controls();
    });
    auto trigger_isbn_search = [this]() {
        const QString raw = is_edit_unlocked() ? isbn_edit_->text() : saved_isbn_;
        const QString norm = normalize_isbn(raw);
        if (!is_valid_isbn(norm)) {
            emit status_message(
                QStringLiteral("Enter a valid ISBN-10 or ISBN-13 to search book metadata"));
            return;
        }
        emit isbn_search_requested(norm);
    };
    connect(isbn_search_btn_, &QToolButton::clicked, this, trigger_isbn_search);
    connect(isbn_edit_, &QLineEdit::returnPressed, this, trigger_isbn_search);
    connect(similar_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_similar_requested);
    connect(references_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::find_references_requested);
    connect(cited_by_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_cited_by_requested);
    connect(coupling_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::find_coupling_requested);
    connect(reveal_btn_, &QToolButton::clicked, this, [this]() {
        const QString resolved = expand_home_path(current_file_path_);
        const QFileInfo info(resolved);
        const QString dir = info.absolutePath();
        if (resolved.isEmpty() || !QFileInfo::exists(dir)) {
            emit status_message(QStringLiteral("Folder not found: %1").arg(dir));
            return;
        }
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(dir))) {
            emit status_message(QStringLiteral("Failed to open folder: %1").arg(dir));
        }
    });
    connect(copy_path_btn_, &QToolButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(expand_home_path(current_file_path_));
        emit status_message(QStringLiteral("Copied file path"));
    });

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        refresh_icons();
        refresh_link_colors();
    });
    refresh_icons();

    clear();
}

bool PaperDetailsWidget::is_edit_unlocked() const noexcept {
    return edit_lock_btn_ != nullptr && edit_lock_btn_->isChecked();
}

void PaperDetailsWidget::set_details(const PaperDetails& details) {
    empty_label_->hide();
    details_body_->show();

    current_details_ = details;
    current_file_path_ = details.file_path;
    saved_doi_ = normalize_doi(details.doi);
    saved_arxiv_id_ = normalize_arxiv_id(details.arxiv_id);
    saved_isbn_ = normalize_isbn(details.isbn);
    doi_fetching_ = false;
    arxiv_fetching_ = false;
    isbn_fetching_ = false;

    type_label_->setText(format_doc_type(details.document_type));
    if (details.enrichment_status == EnrichmentStatus::Unresolved) {
        status_badge_label_->setObjectName(QStringLiteral("detailsUnresolvedBadge"));
        status_badge_label_->setText(QStringLiteral("Unresolved"));
        status_badge_label_->setToolTip(QStringLiteral(
            "Online/LLM enrichment was attempted but could not resolve metadata.\n"
            "Verify title, authors, year, and venue."));
        status_badge_label_->style()->unpolish(status_badge_label_);
        status_badge_label_->style()->polish(status_badge_label_);
        status_badge_label_->show();
        mark_resolved_btn_->show();
    } else if (details.enrichment_status == EnrichmentStatus::Pending) {
        status_badge_label_->setObjectName(QStringLiteral("detailsPendingBadge"));
        status_badge_label_->setText(QStringLiteral("Unenriched"));
        status_badge_label_->setToolTip(QStringLiteral(
            "Metadata extracted locally; online/LLM enrichment has not completed yet."));
        status_badge_label_->style()->unpolish(status_badge_label_);
        status_badge_label_->style()->polish(status_badge_label_);
        status_badge_label_->show();
        mark_resolved_btn_->show();
    } else {
        status_badge_label_->hide();
        mark_resolved_btn_->hide();
    }
    title_label_->setText(details.title.isEmpty() ? QStringLiteral("(Untitled)") : details.title);

    QString file_display = details.file_name.trimmed();
    const QString resolved = expand_home_path(details.file_path);
    if (file_display.isEmpty() && !resolved.isEmpty()) {
        file_display = QFileInfo(resolved).fileName();
    }
    const QString size_str = format_file_size(details.file_size_bytes);
    if (!file_display.isEmpty() && !size_str.isEmpty()) {
        file_display.append(QStringLiteral(" (%1)").arg(size_str));
    }
    file_val_->setTextFormat(Qt::PlainText);
    file_val_->setText(file_display);
    file_val_->setToolTip(resolved);
    form_layout_->setRowVisible(file_row_widget_, !file_display.isEmpty());

    const bool has_file = !resolved.isEmpty();
    reveal_btn_->setEnabled(has_file);
    copy_path_btn_->setEnabled(has_file);
    cite_btn_->setEnabled(true);
    edit_lock_btn_->setEnabled(true);

    similar_btn_->setEnabled(true);
    update_similar_button();
    references_btn_->setText(
        QStringLiteral("Refs (%1)").arg(details.in_library_references_count));
    references_btn_->setEnabled(details.in_library_references_count > 0);
    cited_by_btn_->setText(
        QStringLiteral("Cited By (%1)").arg(details.in_library_cited_by_count));
    cited_by_btn_->setEnabled(details.in_library_cited_by_count > 0);
    coupling_btn_->setEnabled(details.total_references_count > 0 ||
                              details.in_library_references_count > 0);

    set_edit_unlocked(false);
    verticalScrollBar()->setValue(0);
}

void PaperDetailsWidget::restore_read_only_rows() {
    if (!current_details_.has_value()) {
        form_layout_->setRowVisible(authors_row_widget_, false);
        form_layout_->setRowVisible(venue_row_widget_, false);
        form_layout_->setRowVisible(venue_short_edit_, false);
        form_layout_->setRowVisible(date_row_widget_, false);
        form_layout_->setRowVisible(publisher_row_widget_, false);
        form_layout_->setRowVisible(doi_row_widget_, false);
        form_layout_->setRowVisible(arxiv_row_widget_, false);
        form_layout_->setRowVisible(isbn_row_widget_, false);
        form_layout_->setRowVisible(keywords_row_widget_, false);
        abstract_heading_->hide();
        abstract_val_->hide();
        return;
    }

    const PaperDetails& details = *current_details_;
    set_rich_form_row(authors_row_widget_, authors_val_, build_clickable_authors_html(details),
                      QStringLiteral("Click an author to filter library"));

    QString venue_display = details.venue.trimmed();
    const QString v_short = details.venue_short.trimmed();
    if (!v_short.isEmpty() && v_short.compare(venue_display, Qt::CaseInsensitive) != 0) {
        if (venue_display.isEmpty()) {
            venue_display = v_short;
        } else {
            venue_display.append(QStringLiteral(" (%1)").arg(v_short));
        }
    }
    set_form_row(venue_row_widget_, venue_val_, venue_display);
    form_layout_->setRowVisible(venue_short_edit_, false);

    QString date_display = details.publication_date.trimmed();
    if (date_display.isEmpty() && details.year) {
        date_display = QString::number(*details.year);
    }
    set_form_row(date_row_widget_, date_val_, date_display);
    set_form_row(publisher_row_widget_, publisher_val_, details.publisher.trimmed());

    if (saved_doi_.isEmpty()) {
        form_layout_->setRowVisible(doi_row_widget_, false);
    } else {
        const QString doi_url = resolve_doi_url(saved_doi_, doi_resolver_);
        doi_val_->setEnabled(true);
        doi_val_->setTextFormat(Qt::RichText);
        doi_val_->setText(styled_link_html(doi_url, saved_doi_));
        doi_val_->setToolTip(doi_url);
        form_layout_->setRowVisible(doi_row_widget_, true);
    }

    if (saved_arxiv_id_.isEmpty()) {
        form_layout_->setRowVisible(arxiv_row_widget_, false);
    } else {
        const QString arxiv_url = QStringLiteral("https://arxiv.org/abs/") + saved_arxiv_id_;
        arxiv_val_->setEnabled(true);
        arxiv_val_->setTextFormat(Qt::RichText);
        arxiv_val_->setText(
            styled_link_html(arxiv_url, QStringLiteral("arXiv:%1").arg(saved_arxiv_id_)));
        arxiv_val_->setToolTip(arxiv_url);
        form_layout_->setRowVisible(arxiv_row_widget_, true);
    }

    if (saved_isbn_.isEmpty()) {
        form_layout_->setRowVisible(isbn_row_widget_, false);
    } else {
        isbn_val_->setEnabled(true);
        isbn_val_->setTextFormat(Qt::PlainText);
        isbn_val_->setText(saved_isbn_);
        isbn_val_->setToolTip(QStringLiteral("ISBN-13: %1").arg(saved_isbn_));
        form_layout_->setRowVisible(isbn_row_widget_, true);
    }

    set_rich_form_row(keywords_row_widget_, keywords_val_, build_clickable_keywords_html(details),
                      QStringLiteral("Click a keyword to filter library"));

    const QString abs_clean = details.abstract_text.trimmed();
    const bool has_abs = !abs_clean.isEmpty();
    abstract_heading_->setVisible(has_abs);
    abstract_val_->setVisible(has_abs);
    abstract_val_->setText(abs_clean);
}

void PaperDetailsWidget::populate_edit_fields() {
    if (!current_details_.has_value()) {
        return;
    }
    const PaperDetails& details = *current_details_;
    {
        const QSignalBlocker blocker(doc_type_combo_);
        const QString dt = details.document_type.trimmed().isEmpty()
                               ? QStringLiteral("document")
                               : details.document_type.trimmed().toLower();
        int idx = doc_type_combo_->findData(dt);
        if (idx < 0) {
            idx = doc_type_combo_->findData(QStringLiteral("document"));
        }
        doc_type_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    title_edit_->setText(details.title);
    authors_edit_->setText(join_authors_for_edit(details));
    venue_edit_->setText(details.venue.trimmed());
    venue_short_edit_->setText(details.venue_short.trimmed());
    QString date_str = details.publication_date.trimmed();
    if (date_str.isEmpty() && details.year) {
        date_str = QString::number(*details.year);
    }
    date_edit_->setText(date_str);
    publisher_edit_->setText(details.publisher.trimmed());
    {
        const QSignalBlocker blocker(doi_edit_);
        doi_edit_->setText(saved_doi_);
    }
    {
        const QSignalBlocker blocker(arxiv_edit_);
        arxiv_edit_->setText(saved_arxiv_id_);
    }
    {
        const QSignalBlocker blocker(isbn_edit_);
        isbn_edit_->setText(saved_isbn_);
    }
    keywords_edit_->setText(join_keywords_for_edit(details));
    abstract_edit_->setPlainText(details.abstract_text.trimmed());
}

void PaperDetailsWidget::set_edit_unlocked(bool unlocked) {
    const bool active_unlock = unlocked && current_details_.has_value();
    {
        const QSignalBlocker lock_blocker(edit_lock_btn_);
        edit_lock_btn_->setChecked(active_unlock);
    }

    if (active_unlock) {
        populate_edit_fields();
        type_label_->hide();
        doc_type_combo_->show();
        title_label_->hide();
        title_edit_->show();
        edit_actions_bar_->show();

        for (QWidget* row_w :
             {authors_row_widget_, venue_row_widget_, date_row_widget_, publisher_row_widget_,
              doi_row_widget_, arxiv_row_widget_, isbn_row_widget_, keywords_row_widget_}) {
            form_layout_->setRowVisible(row_w, true);
        }
        form_layout_->setRowVisible(venue_short_edit_, true);
        venue_short_edit_->show();

        for (QLabel* lbl : {authors_val_, venue_val_, date_val_, publisher_val_,
                            doi_val_, arxiv_val_, isbn_val_, keywords_val_}) {
            lbl->hide();
        }
        for (QLineEdit* ed : {authors_edit_, venue_edit_, date_edit_, publisher_edit_,
                              doi_edit_, arxiv_edit_, isbn_edit_, keywords_edit_}) {
            ed->show();
        }

        abstract_heading_->show();
        abstract_val_->hide();
        abstract_edit_->show();

        edit_lock_btn_->setToolTip(QStringLiteral("Lock fields (discard unsaved edits)"));
        title_edit_->setFocus();
        title_edit_->selectAll();
    } else {
        doc_type_combo_->hide();
        type_label_->show();
        title_edit_->hide();
        title_label_->show();
        edit_actions_bar_->hide();
        venue_short_edit_->hide();
        abstract_edit_->hide();

        for (QLineEdit* ed : {authors_edit_, venue_edit_, date_edit_, publisher_edit_,
                              doi_edit_, arxiv_edit_, isbn_edit_, keywords_edit_}) {
            ed->hide();
        }
        for (QLabel* lbl : {authors_val_, venue_val_, date_val_, publisher_val_,
                            doi_val_, arxiv_val_, isbn_val_, keywords_val_}) {
            lbl->show();
        }

        restore_read_only_rows();
        edit_lock_btn_->setToolTip(QStringLiteral("Unlock all metadata fields to edit"));
    }

    update_doi_controls();
    update_arxiv_controls();
    update_isbn_controls();
    refresh_doi_icons();
    content_dirty_ = true;
    sync_content_geometry(true);
}

void PaperDetailsWidget::emit_save_metadata() {
    if (!current_details_.has_value()) {
        return;
    }
    const QString title_clean = title_edit_->text().trimmed();
    if (title_clean.isEmpty()) {
        emit status_message(QStringLiteral("Title cannot be empty"));
        title_edit_->setFocus();
        return;
    }

    EditablePaperMetadata meta;
    meta.title = title_clean;
    const QString selected_type = doc_type_combo_->currentData().toString().trimmed().toLower();
    meta.document_type = selected_type.isEmpty() ? QStringLiteral("document") : selected_type;
    meta.authors = parse_authors_text(authors_edit_->text(), meta.has_et_al);
    meta.venue = venue_edit_->text().trimmed();
    meta.venue_short = venue_short_edit_->text().trimmed();
    const QString raw_date = date_edit_->text().trimmed();
    meta.year = extract_year(raw_date);
    if (!raw_date.isEmpty()) {
        // Store full date string when specified, or canonical year string if only YYYY was entered.
        meta.publication_date = raw_date;
    }
    meta.publisher = publisher_edit_->text().trimmed();
    meta.doi = normalize_doi(doi_edit_->text());
    meta.arxiv_id = normalize_arxiv_id(arxiv_edit_->text());
    meta.isbn = normalize_isbn(isbn_edit_->text());
    meta.keywords = parse_keywords_text(keywords_edit_->text());
    meta.abstract_text = abstract_edit_->toPlainText().trimmed();

    emit metadata_save_requested(current_details_->id, meta);
}

void PaperDetailsWidget::set_snippets(const std::vector<TextSnippet>& snippets) {
    current_snippets_ = snippets;
    snippets_expanded_ = false;
    render_snippets();
}

void PaperDetailsWidget::render_snippets() {
    while (QLayoutItem* item = snippets_layout_->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->setObjectName(QString());
            for (QObject* child : w->findChildren<QObject*>()) {
                child->setObjectName(QString());
            }
            w->deleteLater();
        }
        delete item;
    }

    if (current_snippets_.empty()) {
        snippets_heading_->setText(QStringLiteral("SEARCH MATCHES"));
        snippets_heading_->hide();
        snippets_box_->hide();
        content_dirty_ = true;
        sync_content_geometry(true);
        return;
    }

    snippets_heading_->setText(
        QStringLiteral("SEARCH MATCHES (%1)").arg(current_snippets_.size()));

    static constexpr std::size_t kInitialSnippetLimit = 12;
    const std::size_t render_count =
        snippets_expanded_ ? current_snippets_.size()
                           : std::min(kInitialSnippetLimit, current_snippets_.size());

    for (std::size_t i = 0; i < render_count; ++i) {
        const TextSnippet& snip = current_snippets_[i];
        auto* lbl = new QLabel(snippets_box_);
        lbl->setObjectName(QStringLiteral("detailsSnippetLabel"));
        lbl->setWordWrap(true);
        lbl->setTextFormat(Qt::RichText);
        lbl->setTextInteractionFlags(Qt::TextBrowserInteraction);
        lbl->setOpenExternalLinks(false);
        if (current_font_.pointSizeF() > 0.0) {
            lbl->setFont(current_font_);
        }

        const QString jump_link =
            styled_link_html(QStringLiteral("mouse-jump-idx:%1").arg(i),
                             QStringLiteral("Jump to PDF \u2192"));
        lbl->setText(QStringLiteral("<b>#%1 [%2]</b> %3 &nbsp;%4")
                         .arg(i + 1)
                         .arg(snip.field.toHtmlEscaped(), snip.html, jump_link));
        lbl->setToolTip(QStringLiteral("Open PDF and jump to '%1'").arg(snip.search_term));

        connect(lbl, &QLabel::linkActivated, this, [this](const QString& link) {
            static constexpr QStringView kPrefix = u"mouse-jump-idx:";
            if (link.startsWith(kPrefix)) {
                bool ok = false;
                const std::size_t idx = link.mid(kPrefix.size()).toULongLong(&ok);
                if (ok && idx < current_snippets_.size()) {
                    emit snippet_clicked(current_snippets_[idx]);
                }
            }
        });
        snippets_layout_->addWidget(lbl);
    }

    if (!snippets_expanded_ && current_snippets_.size() > kInitialSnippetLimit) {
        auto* show_all_btn = new QPushButton(
            QStringLiteral("Show all %1 matches").arg(current_snippets_.size()), snippets_box_);
        show_all_btn->setObjectName(QStringLiteral("ghostButton"));
        show_all_btn->setFocusPolicy(Qt::NoFocus);
        if (current_font_.pointSizeF() > 0.0) {
            show_all_btn->setFont(current_font_);
        }
        connect(show_all_btn, &QPushButton::clicked, this, [this]() {
            snippets_expanded_ = true;
            render_snippets();
        });
        snippets_layout_->addWidget(show_all_btn, 0, Qt::AlignLeft);
    }

    snippets_heading_->show();
    snippets_box_->show();
    content_dirty_ = true;
    sync_content_geometry(true);
}

void PaperDetailsWidget::clear_snippets() {
    current_snippets_.clear();
    snippets_expanded_ = false;
    render_snippets();
}

void PaperDetailsWidget::clear() {
    current_details_.reset();
    current_file_path_.clear();
    saved_doi_.clear();
    saved_arxiv_id_.clear();
    saved_isbn_.clear();
    doi_fetching_ = false;
    arxiv_fetching_ = false;
    isbn_fetching_ = false;
    set_edit_unlocked(false);
    edit_lock_btn_->setEnabled(false);
    update_similar_button();
    clear_snippets();
    status_badge_label_->hide();
    mark_resolved_btn_->hide();
    details_body_->hide();
    empty_label_->show();
    content_dirty_ = true;
    sync_content_geometry(true);
}

void PaperDetailsWidget::apply_font(const QFont& base_font) {
    current_font_ = base_font;
    setFont(base_font);
    content_widget_->setFont(base_font);

    for (QLabel* lbl : content_widget_->findChildren<QLabel*>()) {
        lbl->setFont(base_font);
    }
    for (QPushButton* btn : content_widget_->findChildren<QPushButton*>()) {
        btn->setFont(base_font);
    }
    for (QLineEdit* ed : content_widget_->findChildren<QLineEdit*>()) {
        ed->setFont(base_font);
    }
    if (doc_type_combo_ != nullptr) {
        doc_type_combo_->setFont(base_font);
    }
    if (abstract_edit_ != nullptr) {
        abstract_edit_->setFont(base_font);
    }

    const double base_pt = base_font.pointSizeF();
    const QFont mono = ThemeManager::instance().mono_font(base_pt > 0.0 ? base_pt - 0.5 : -1.0);
    for (QLabel* mlbl : {doi_val_, arxiv_val_, isbn_val_, date_val_}) {
        if (mlbl != nullptr) {
            mlbl->setFont(mono);
        }
    }
    for (QLineEdit* med : {doi_edit_, arxiv_edit_, isbn_edit_, date_edit_}) {
        if (med != nullptr) {
            med->setFont(mono);
        }
    }

    const int btn_sz = std::max(24, QFontMetrics(base_font).height() + 8);
    const int icon_sz = std::max(13, btn_sz - 10);
    for (QToolButton* btn :
         {edit_lock_btn_, doi_search_btn_, arxiv_search_btn_, isbn_search_btn_, reveal_btn_,
          copy_path_btn_}) {
        if (btn != nullptr) {
            btn->setFont(base_font);
            btn->setFixedSize(btn_sz, btn_sz);
            btn->setIconSize(QSize(icon_sz, icon_sz));
        }
    }
    refresh_icons();

    QFont title_font = base_font;
    title_font.setWeight(QFont::DemiBold);
    if (base_pt > 0.0) {
        title_font.setPointSizeF(base_pt + 2.5);
    }
    title_label_->setFont(title_font);

    QFont heading_font = base_font;
    heading_font.setWeight(QFont::DemiBold);
    heading_font.setLetterSpacing(QFont::PercentageSpacing, 105.0);
    if (base_pt > 1.5) {
        heading_font.setPointSizeF(std::max(7.5, base_pt - 1.5));
    }
    explore_heading_->setFont(heading_font);
    abstract_heading_->setFont(heading_font);
    snippets_heading_->setFont(heading_font);

    QFont badge_font = base_font;
    if (base_pt > 1.5) {
        badge_font.setPointSizeF(std::max(7.5, base_pt - 1.2));
    }
    badge_font.setWeight(QFont::DemiBold);
    type_label_->setFont(badge_font);
    status_badge_label_->setFont(badge_font);
    mark_resolved_btn_->setFont(badge_font);

    content_dirty_ = true;
    sync_content_geometry(true);
}

void PaperDetailsWidget::set_live_resize_active(bool active) {
    if (live_resize_active_ == active) {
        return;
    }
    live_resize_active_ = active;
    if (!active) {
        if (reflow_timer_ != nullptr) {
            reflow_timer_->stop();
        }
        if (pending_width_reflow_ || content_dirty_ ||
            (viewport() != nullptr && viewport()->width() != laid_out_width_)) {
            pending_width_reflow_ = false;
            sync_content_geometry(false);
        }
    }
}

void PaperDetailsWidget::resizeEvent(QResizeEvent* event) {
    QScrollArea::resizeEvent(event);
    handle_viewport_resized();
}

bool PaperDetailsWidget::viewportEvent(QEvent* event) {
    const bool handled = QScrollArea::viewportEvent(event);
    if (event != nullptr && event->type() == QEvent::Resize) {
        handle_viewport_resized();
    }
    return handled;
}

void PaperDetailsWidget::showEvent(QShowEvent* event) {
    QScrollArea::showEvent(event);
    sync_content_geometry(true);
}

void PaperDetailsWidget::handle_viewport_resized() {
    if (syncing_geometry_ || viewport() == nullptr) {
        return;
    }
    const int vp_w = viewport()->width();
    if (vp_w <= 0) {
        return;
    }
    if (!content_dirty_ && vp_w == laid_out_width_) {
        sync_content_geometry(false);
        return;
    }
    if (live_resize_active_) {
        pending_width_reflow_ = true;
        if (reflow_timer_ != nullptr) {
            reflow_timer_->start();
        }
        return;
    }
    sync_content_geometry(false);
}

void PaperDetailsWidget::sync_content_geometry(bool force) {
    if (syncing_geometry_ || content_widget_ == nullptr || viewport() == nullptr) {
        return;
    }
    const int vp_w = viewport()->width();
    const int vp_h = viewport()->height();
    if (vp_w <= 0) {
        return;
    }

    if (!force && !content_dirty_ && vp_w == laid_out_width_) {
        const int target_h = std::max(laid_out_min_height_, vp_h);
        if (content_widget_->height() != target_h) {
            content_widget_->resize(laid_out_width_, target_h);
        }
        return;
    }

    const ScopeFlagGuard guard(syncing_geometry_);
    for (int pass = 0; pass < 2; ++pass) {
        const int cur_w = viewport()->width();
        const int cur_h = viewport()->height();
        if (cur_w <= 0) {
            break;
        }
        content_dirty_ = false;
        laid_out_width_ = cur_w;

        QLayout* lay = content_widget_->layout();
        invalidate_layout_tree(lay);
        int pref_h = (lay != nullptr && lay->hasHeightForWidth())
                         ? lay->heightForWidth(cur_w)
                         : content_widget_->sizeHint().height();
        if (pref_h <= 0) {
            pref_h = content_widget_->sizeHint().height();
        }
        laid_out_min_height_ = pref_h;

        const int target_h = std::max(pref_h, cur_h);
        if (content_widget_->width() != cur_w || content_widget_->height() != target_h) {
            content_widget_->resize(cur_w, target_h);
        }
        if (lay != nullptr) {
            lay->activate();
        }
        if (viewport()->width() == cur_w) {
            break;
        }
    }
}

void PaperDetailsWidget::set_doi_fetching(bool fetching) {
    if (doi_fetching_ == fetching) {
        return;
    }
    doi_fetching_ = fetching;
    update_doi_controls();
    refresh_doi_icons();
}

void PaperDetailsWidget::set_arxiv_fetching(bool fetching) {
    if (arxiv_fetching_ == fetching) {
        return;
    }
    arxiv_fetching_ = fetching;
    update_arxiv_controls();
    refresh_doi_icons();
}

void PaperDetailsWidget::set_isbn_fetching(bool fetching) {
    if (isbn_fetching_ == fetching) {
        return;
    }
    isbn_fetching_ = fetching;
    update_isbn_controls();
    refresh_doi_icons();
}

void PaperDetailsWidget::update_doi_controls() {
    const QString candidate =
        normalize_doi(is_edit_unlocked() ? doi_edit_->text() : saved_doi_);
    const bool valid = is_valid_doi(candidate);
    doi_search_btn_->setEnabled(!doi_fetching_ && valid);
    if (doi_fetching_) {
        doi_search_btn_->setToolTip(QStringLiteral("Fetching metadata from CrossRef..."));
    } else if (valid) {
        doi_search_btn_->setToolTip(
            QStringLiteral("Search CrossRef / OpenAlex / DataCite for \"%1\" & preview metadata update")
                .arg(candidate));
    } else {
        doi_search_btn_->setToolTip(
            QStringLiteral("Unlock metadata and enter a valid DOI (10.xxxx/...) to search CrossRef"));
    }
}

void PaperDetailsWidget::update_arxiv_controls() {
    const QString candidate =
        normalize_arxiv_id(is_edit_unlocked() ? arxiv_edit_->text() : saved_arxiv_id_);
    const bool valid = is_valid_arxiv_id(candidate);
    arxiv_search_btn_->setEnabled(!arxiv_fetching_ && valid);
    if (arxiv_fetching_) {
        arxiv_search_btn_->setToolTip(QStringLiteral("Fetching metadata from arXiv..."));
    } else if (valid) {
        arxiv_search_btn_->setToolTip(
            QStringLiteral("Search arXiv for \"%1\" & preview metadata update").arg(candidate));
    } else {
        arxiv_search_btn_->setToolTip(QStringLiteral(
            "Unlock metadata and enter a valid arXiv ID (e.g. 2401.12345) to search arXiv"));
    }
}

void PaperDetailsWidget::update_isbn_controls() {
    const QString candidate =
        normalize_isbn(is_edit_unlocked() ? isbn_edit_->text() : saved_isbn_);
    const bool valid = is_valid_isbn(candidate);
    isbn_search_btn_->setEnabled(!isbn_fetching_ && valid);
    if (isbn_fetching_) {
        isbn_search_btn_->setToolTip(QStringLiteral("Fetching metadata by ISBN..."));
    } else if (valid) {
        isbn_search_btn_->setToolTip(
            QStringLiteral("Search CrossRef / Open Library / Google Books for \"%1\" & preview "
                           "metadata update")
                .arg(candidate));
    } else {
        isbn_search_btn_->setToolTip(QStringLiteral(
            "Unlock metadata and enter a valid ISBN-10/ISBN-13 to search book metadata"));
    }
}

void PaperDetailsWidget::update_similar_button() {
    if (similar_btn_ == nullptr) {
        return;
    }
    const ThemeTokens& t = ThemeManager::instance().tokens();
    const bool has_emb = current_details_.has_value() && current_details_->has_embedding;
    if (has_emb) {
        similar_btn_->setText(QStringLiteral("Similar (AI)"));
        similar_btn_->setIcon(icon(IconId::Sparkles, t.accent, 13));
        similar_btn_->setToolTip(
            QStringLiteral("Rank library by AI semantic embeddings (mean-centered cosine)"));
    } else {
        similar_btn_->setText(QStringLiteral("Similar (Lexical)"));
        similar_btn_->setIcon(icon(IconId::Search, t.status_warning, 13));
        similar_btn_->setToolTip(QStringLiteral(
            "No AI embedding stored for this document — ranks by lexical keyword match (FTS5 BM25)"));
    }
}

void PaperDetailsWidget::refresh_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (reveal_btn_ != nullptr) {
        reveal_btn_->setIcon(icon(IconId::FolderOpen, t.text_secondary, 13));
    }
    if (copy_path_btn_ != nullptr) {
        copy_path_btn_->setIcon(icon(IconId::Copy, t.text_secondary, 13));
    }
    if (cite_btn_ != nullptr) {
        cite_btn_->setIcon(icon(IconId::Quote, t.text_secondary, 14));
    }
    update_similar_button();
    if (references_btn_ != nullptr) {
        references_btn_->setIcon(icon(IconId::References, t.text_secondary, 13));
    }
    if (cited_by_btn_ != nullptr) {
        cited_by_btn_->setIcon(icon(IconId::CitedBy, t.text_secondary, 13));
    }
    if (coupling_btn_ != nullptr) {
        coupling_btn_->setIcon(icon(IconId::SharedRefs, t.text_secondary, 13));
    }
    refresh_doi_icons();
}

void PaperDetailsWidget::refresh_link_colors() {
    if (!current_details_.has_value()) {
        return;
    }
    const PaperDetails& details = *current_details_;
    const bool unlocked = is_edit_unlocked();
    set_rich_form_row(authors_row_widget_, authors_val_, build_clickable_authors_html(details),
                      QStringLiteral("Click an author to filter library"));
    set_rich_form_row(keywords_row_widget_, keywords_val_, build_clickable_keywords_html(details),
                      QStringLiteral("Click a keyword to filter library"));

    if (!unlocked && !saved_arxiv_id_.isEmpty()) {
        const QString arxiv_url = QStringLiteral("https://arxiv.org/abs/") + saved_arxiv_id_;
        arxiv_val_->setText(
            styled_link_html(arxiv_url, QStringLiteral("arXiv:%1").arg(saved_arxiv_id_)));
    }
    if (!unlocked && !saved_doi_.isEmpty()) {
        const QString doi_url = resolve_doi_url(saved_doi_, doi_resolver_);
        doi_val_->setText(styled_link_html(doi_url, saved_doi_));
        doi_val_->setToolTip(doi_url);
    }
    if (!current_snippets_.empty()) {
        render_snippets();
    }
    if (unlocked) {
        form_layout_->setRowVisible(authors_row_widget_, true);
        form_layout_->setRowVisible(keywords_row_widget_, true);
        form_layout_->setRowVisible(doi_row_widget_, true);
        form_layout_->setRowVisible(arxiv_row_widget_, true);
        form_layout_->setRowVisible(isbn_row_widget_, true);
    }
    content_dirty_ = true;
    sync_content_geometry(true);
}

void PaperDetailsWidget::set_doi_resolver(const QString& resolver) {
    const QString normalized = normalize_doi_resolver(resolver);
    if (doi_resolver_ == normalized) {
        return;
    }
    doi_resolver_ = normalized;
    if (!is_edit_unlocked() && !saved_doi_.isEmpty() && doi_val_ != nullptr) {
        const QString doi_url = resolve_doi_url(saved_doi_, doi_resolver_);
        doi_val_->setText(styled_link_html(doi_url, saved_doi_));
        doi_val_->setToolTip(doi_url);
    }
}

void PaperDetailsWidget::refresh_doi_icons() {
    if (edit_lock_btn_ == nullptr || doi_search_btn_ == nullptr) {
        return;
    }
    const ThemeTokens& t = ThemeManager::instance().tokens();
    const bool unlocked = is_edit_unlocked();
    edit_lock_btn_->setIcon(
        icon(unlocked ? IconId::Unlock : IconId::Lock,
             unlocked ? t.status_warning : t.text_secondary, 13));
    doi_search_btn_->setIcon(icon(doi_fetching_ ? IconId::Hourglass : IconId::Search,
                                  doi_fetching_ ? t.accent : t.text_secondary, 13));
    if (arxiv_search_btn_ != nullptr) {
        arxiv_search_btn_->setIcon(icon(arxiv_fetching_ ? IconId::Hourglass : IconId::Search,
                                        arxiv_fetching_ ? t.accent : t.text_secondary, 13));
    }
    if (isbn_search_btn_ != nullptr) {
        isbn_search_btn_->setIcon(icon(isbn_fetching_ ? IconId::Hourglass : IconId::Search,
                                       isbn_fetching_ ? t.accent : t.text_secondary, 13));
    }
}

void PaperDetailsWidget::add_meta_row(const QString& label_text, QWidget* field_widget) {
    auto* key_label = new QLabel(label_text, meta_card_);
    key_label->setObjectName(QStringLiteral("detailsMetaLabel"));
    key_label->setAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->addRow(key_label, field_widget);
}

void PaperDetailsWidget::set_form_row(QWidget* row_widget,
                                      QLabel* field_label,
                                      const QString& value,
                                      const QString& tooltip) {
    const bool visible = !value.isEmpty();
    field_label->setTextFormat(Qt::PlainText);
    field_label->setText(value);
    field_label->setToolTip(tooltip);
    form_layout_->setRowVisible(row_widget, visible);
}

void PaperDetailsWidget::set_rich_form_row(QWidget* row_widget,
                                           QLabel* field_label,
                                           const QString& html,
                                           const QString& tooltip) {
    const bool visible = !html.trimmed().isEmpty();
    field_label->setTextFormat(Qt::RichText);
    field_label->setText(html);
    field_label->setToolTip(tooltip);
    form_layout_->setRowVisible(row_widget, visible);
}

void PaperDetailsWidget::set_link_row(QWidget* row_widget,
                                      QLabel* field_label,
                                      const QString& display,
                                      const QString& url) {
    const bool visible = !display.isEmpty() && !url.isEmpty();
    if (visible) {
        field_label->setTextFormat(Qt::RichText);
        field_label->setText(styled_link_html(url, display));
        field_label->setToolTip(url);
    } else {
        field_label->clear();
        field_label->setToolTip(QString());
    }
    form_layout_->setRowVisible(row_widget, visible);
}

}  // namespace mouse
