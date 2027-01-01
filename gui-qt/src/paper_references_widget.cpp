#include "paper_references_widget.hpp"
#include "database.hpp"
#include "icons.hpp"
#include "secret_store.hpp"
#include "settings.hpp"
#include "shared_rate_limit.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QRegularExpression>
#include <QShowEvent>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace mouse {

namespace {

constexpr int kRoleRefIndex = Qt::UserRole;
constexpr int kRoleInLibrary = Qt::UserRole + 1;
constexpr int kRoleYearText = Qt::UserRole + 2;

class ReferenceBadgeDelegate final : public QStyledItemDelegate {
public:
    explicit ReferenceBadgeDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
        opt.text.clear();
        style->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, painter, opt.widget);

        const ThemeTokens& t = ThemeManager::instance().tokens();
        const bool in_lib = index.data(kRoleInLibrary).toBool();
        const QString year_text = index.data(kRoleYearText).toString();
        const double base_pt = opt.font.pointSizeF();
        const QFont mono = ThemeManager::instance().mono_font(
            base_pt > 1.0 ? std::max(7.5, base_pt - 0.5) : -1.0);
        const QFontMetrics mono_fm(mono);

        if (in_lib) {
            QFont badge_font = ThemeManager::instance().ui_font(
                base_pt > 2.0 ? std::max(7.0, base_pt - 1.8) : -1.0, QFont::DemiBold);
            const QFontMetrics badge_fm(badge_font);
            const QString badge_text = QStringLiteral("In Lib");
            const int badge_w = std::min(opt.rect.width() - 8, badge_fm.horizontalAdvance(badge_text) + 12);
            const int badge_h = badge_fm.height() + 4;
            const int top_y = opt.rect.top() + 5;
            const QRectF pill_rect(opt.rect.left() + (opt.rect.width() - badge_w) / 2.0,
                                   top_y, badge_w, badge_h);

            painter->setPen(QPen(t.status_success_border, 1.0));
            painter->setBrush(t.status_success_bg);
            painter->drawRoundedRect(pill_rect, 4.0, 4.0);

            painter->setPen(t.status_success);
            painter->setFont(badge_font);
            painter->drawText(pill_rect, Qt::AlignCenter, badge_text);

            const QRect year_rect(opt.rect.left(), top_y + badge_h + 2,
                                  opt.rect.width(), mono_fm.height() + 2);
            painter->setPen(t.text_muted);
            painter->setFont(mono);
            painter->drawText(year_rect, Qt::AlignHCenter | Qt::AlignTop, year_text);
        } else {
            const QRect year_rect = opt.rect.adjusted(4, 5, -4, -4);
            painter->setPen(t.text_muted);
            painter->setFont(mono);
            painter->drawText(year_rect, Qt::AlignHCenter | Qt::AlignTop, year_text);
        }

        painter->restore();
    }
};

[[nodiscard]] QString strip_html_tags(const QString& input) {
    QString out = input;
    static const QRegularExpression tag_re(QStringLiteral("<[^>]*>"));
    out.remove(tag_re);
    return out.simplified();
}

[[nodiscard]] QString effective_ref_doi(const PaperReference& ref) {
    QString doi = normalize_doi(ref.doi);
    if (!doi.isEmpty()) {
        return doi;
    }
    static const QRegularExpression embedded_doi_re(
        QStringLiteral(R"((10\.\d{4,9}/[^\s<>\]"']+))"),
        QRegularExpression::CaseInsensitiveOption);
    for (const QString* field : {&ref.raw_citation, &ref.title}) {
        const auto m = embedded_doi_re.match(*field);
        if (m.hasMatch()) {
            QString candidate = m.captured(1);
            while (!candidate.isEmpty() &&
                   (candidate.endsWith(QLatin1Char('.')) || candidate.endsWith(QLatin1Char(',')) ||
                    candidate.endsWith(QLatin1Char(';')) || candidate.endsWith(QLatin1Char(')')))) {
                candidate.chop(1);
            }
            doi = normalize_doi(candidate);
            if (!doi.isEmpty()) {
                return doi;
            }
        }
    }
    return {};
}

[[nodiscard]] bool is_bare_doi_text(const QString& raw, const QString& doi) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return true;
    }
    static const QRegularExpression bare_doi_re(
        QStringLiteral(R"(^(?:https?://(?:dx\.)?doi\.org/|doi:\s*)?10\.\d{4,9}/\S+$)"),
        QRegularExpression::CaseInsensitiveOption);
    if (bare_doi_re.match(trimmed).hasMatch()) {
        return true;
    }
    if (!doi.trimmed().isEmpty()) {
        const QString norm_raw = normalize_doi(trimmed);
        const QString norm_doi = normalize_doi(doi);
        if (!norm_raw.isEmpty() && norm_raw.compare(norm_doi, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] ResolvedRefMetadata crossref_work_to_resolved(const CrossRefWork& work,
                                                          const QString& fallback_doi) {
    ResolvedRefMetadata item;
    item.doi = work.doi.isEmpty() ? normalize_doi(fallback_doi) : normalize_doi(work.doi);
    item.title = work.title.simplified();
    item.year = work.year;
    item.venue = !work.venue.trimmed().isEmpty() ? work.venue.trimmed() : work.venue_short.trimmed();
    item.abstract_text = work.abstract_text.trimmed();

    QStringList author_names;
    bool has_more = false;
    for (const AuthorName& a : work.authors) {
        const QString disp = a.display_name();
        if (disp.isEmpty()) {
            continue;
        }
        if (author_names.size() < 3) {
            author_names.append(disp);
        } else {
            has_more = true;
            break;
        }
    }
    if (!author_names.isEmpty()) {
        item.authors_display = author_names.join(QStringLiteral(", "));
        if (has_more) {
            item.authors_display.append(QStringLiteral(" et al."));
        }
    }
    return item;
}

[[nodiscard]] QString build_ref_display_text(const PaperReference& ref) {
    QString text;
    const bool no_structured = ref.authors_display.trimmed().isEmpty() &&
                               ref.title.trimmed().isEmpty() &&
                               ref.venue.trimmed().isEmpty();

    if (no_structured) {
        const QString raw_clean = strip_html_tags(ref.raw_citation);
        if (!raw_clean.isEmpty() && !is_bare_doi_text(raw_clean, ref.doi)) {
            text.append(raw_clean);
        }
    } else {
        if (!ref.authors_display.isEmpty()) {
            text.append(ref.authors_display);
        }
        if (!ref.title.isEmpty()) {
            if (!text.isEmpty()) {
                text.append(QStringLiteral("\n"));
            }
            text.append(ref.title);
        }
    }

    QStringList tail;
    if (!ref.venue.isEmpty()) {
        tail.append(ref.venue);
    }
    if (!ref.doi.isEmpty()) {
        tail.append(QStringLiteral("DOI: ") + ref.doi);
    } else if (!ref.arxiv_id.isEmpty()) {
        tail.append(QStringLiteral("arXiv:") + ref.arxiv_id);
    }
    if (!tail.isEmpty()) {
        if (!text.isEmpty()) {
            text.append(QStringLiteral("\n"));
        }
        text.append(tail.join(QStringLiteral("  |  ")));
    }

    if (text.isEmpty()) {
        return ref.raw_citation;
    }
    return text;
}

[[nodiscard]] QString build_ref_copy_text(const PaperReference& ref) {
    if (!ref.raw_citation.trimmed().isEmpty()) {
        return ref.raw_citation.trimmed();
    }
    return build_ref_display_text(ref).replace(QLatin1Char('\n'), QStringLiteral(" "));
}

}  // namespace

PaperReferencesWidget::PaperReferencesWidget(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto* filter_row = new QHBoxLayout();
    filter_row->setSpacing(6);

    filter_edit_ = new QLineEdit(this);
    filter_edit_->setObjectName(QStringLiteral("searchInput"));
    filter_edit_->setClearButtonEnabled(true);
    filter_edit_->setPlaceholderText(QStringLiteral("Filter references..."));
    filter_icon_action_ = filter_edit_->addAction(QIcon(), QLineEdit::LeadingPosition);

    in_library_btn_ = new QToolButton(this);
    in_library_btn_->setObjectName(QStringLiteral("filterChipButton"));
    in_library_btn_->setText(QStringLiteral("In Library"));
    in_library_btn_->setCheckable(true);
    in_library_btn_->setFocusPolicy(Qt::NoFocus);
    in_library_btn_->setToolTip(QStringLiteral("Show only references present in your library"));

    resolve_dois_btn_ = new QToolButton(this);
    resolve_dois_btn_->setObjectName(QStringLiteral("filterChipButton"));
    resolve_dois_btn_->setFocusPolicy(Qt::NoFocus);
    resolve_dois_btn_->setToolTip(QStringLiteral(
        "Resolve titles, authors, and venues for bare-DOI references via OpenAlex and CrossRef"));
    resolve_dois_btn_->hide();

    filter_row->addWidget(filter_edit_, 1);
    filter_row->addWidget(in_library_btn_);
    filter_row->addWidget(resolve_dois_btn_);
    root->addLayout(filter_row);

    summary_label_ = new QLabel(QStringLiteral("0 references"), this);
    summary_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    root->addWidget(summary_label_);

    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(2);
    tree_->setHeaderLabels({QStringLiteral("Ref"), QStringLiteral("Reference")});
    tree_->setRootIsDecorated(false);
    tree_->setAlternatingRowColors(false);
    tree_->setWordWrap(true);
    tree_->setUniformRowHeights(false);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->header()->setStretchLastSection(true);
    tree_->setColumnWidth(0, 74);
    tree_->setItemDelegateForColumn(0, new ReferenceBadgeDelegate(tree_));
    root->addWidget(tree_, 1);

    empty_label_ = new QLabel(QStringLiteral("No parsed references for this document."), this);
    empty_label_->setObjectName(QStringLiteral("detailsEmptyLabel"));
    empty_label_->setAlignment(Qt::AlignCenter);
    root->addWidget(empty_label_, 1);

    connect(filter_edit_, &QLineEdit::textChanged, this, [this]() {
        if (isVisible()) {
            tree_dirty_ = false;
            rebuild_tree();
        } else {
            tree_dirty_ = true;
        }
    });
    connect(in_library_btn_, &QToolButton::toggled, this, [this]() {
        if (isVisible()) {
            tree_dirty_ = false;
            rebuild_tree();
        } else {
            tree_dirty_ = true;
        }
    });
    connect(tree_, &QTreeWidget::itemActivated, this,
            [this](QTreeWidgetItem* item, int) { activate_item(item); });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this,
            &PaperReferencesWidget::show_context_menu);

    nam_ = new QNetworkAccessManager(this);
    crossref_step_timer_ = new QTimer(this);
    crossref_step_timer_->setSingleShot(true);
    connect(crossref_step_timer_, &QTimer::timeout, this,
            [this]() { start_next_crossref_step(resolve_generation_); });

    connect(resolve_dois_btn_, &QToolButton::clicked, this,
            [this]() { start_doi_resolution(true); });

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this,
            &PaperReferencesWidget::refresh_icons);
    refresh_icons();

    clear();
}

PaperReferencesWidget::~PaperReferencesWidget() {
    abort_active_resolution();
}

void PaperReferencesWidget::set_database_path(std::filesystem::path db_path) {
    db_path_ = std::move(db_path);
}

void PaperReferencesWidget::refresh_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (filter_icon_action_ != nullptr) {
        filter_icon_action_->setIcon(icon(IconId::Search, t.text_muted, 14));
    }
    if (tree_ != nullptr && tree_->viewport() != nullptr) {
        tree_->viewport()->update();
    }
}

void PaperReferencesWidget::set_references(std::vector<PaperReference> refs) {
    abort_active_resolution();
    references_ = std::move(refs);
    auto_resolve_attempted_for_current_refs_ = false;
    update_resolve_button();

    if (isVisible()) {
        tree_dirty_ = false;
        rebuild_tree();
        if (!db_path_.empty() && count_unresolved_doi_refs() > 0) {
            auto_resolve_attempted_for_current_refs_ = true;
            start_doi_resolution(false);
        }
        return;
    }

    tree_dirty_ = true;
    if (tree_->topLevelItemCount() > 0) {
        tree_->clear();
    }
    tree_->hide();
    if (references_.empty()) {
        summary_label_->setText(QStringLiteral("0 references"));
        empty_label_->setText(QStringLiteral("No parsed references for this document."));
        empty_label_->show();
    } else {
        int total_in_lib = 0;
        for (const PaperReference& ref : references_) {
            if (!ref.resolved_document_id.isEmpty()) {
                ++total_in_lib;
            }
        }
        summary_label_->setText(QStringLiteral("%1 references (%2 in library)")
                                    .arg(references_.size())
                                    .arg(total_in_lib));
        empty_label_->hide();
    }
}

void PaperReferencesWidget::clear() {
    abort_active_resolution();
    tree_dirty_ = false;
    auto_resolve_attempted_for_current_refs_ = false;
    references_.clear();
    update_resolve_button();
    tree_->clear();
    tree_->hide();
    empty_label_->setText(QStringLiteral("Select a document to view references."));
    empty_label_->show();
    summary_label_->setText(QStringLiteral("0 references"));
}

void PaperReferencesWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (tree_dirty_) {
        tree_dirty_ = false;
        rebuild_tree();
    }
    if (!auto_resolve_attempted_for_current_refs_ && !db_path_.empty() &&
        count_unresolved_doi_refs() > 0) {
        auto_resolve_attempted_for_current_refs_ = true;
        start_doi_resolution(false);
    }
}

void PaperReferencesWidget::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    if (tree_->topLevelItemCount() > 0) {
        tree_->clear();
        tree_->hide();
        tree_dirty_ = true;
    }
}

void PaperReferencesWidget::rebuild_tree() {
    tree_->clear();

    if (references_.empty()) {
        tree_->hide();
        empty_label_->setText(QStringLiteral("No parsed references for this document."));
        empty_label_->show();
        summary_label_->setText(QStringLiteral("0 references"));
        return;
    }

    const QString needle = filter_edit_->text().trimmed();
    const bool lib_only = in_library_btn_->isChecked();

    int total_in_lib = 0;
    int shown_count = 0;
    for (std::size_t i = 0; i < references_.size(); ++i) {
        const PaperReference& ref = references_[i];
        const bool in_lib = !ref.resolved_document_id.isEmpty();
        if (in_lib) {
            ++total_in_lib;
        }
        if (lib_only && !in_lib) {
            continue;
        }

        const QString display = build_ref_display_text(ref);
        const QString year_str =
            ref.year.has_value() ? QString::number(*ref.year) : QStringLiteral("-");
        if (!needle.isEmpty()) {
            const bool matches =
                display.contains(needle, Qt::CaseInsensitive) ||
                ref.raw_citation.contains(needle, Qt::CaseInsensitive) ||
                year_str.contains(needle, Qt::CaseInsensitive);
            if (!matches) {
                continue;
            }
        }

        auto* item = new QTreeWidgetItem(tree_);
        item->setData(0, kRoleRefIndex, static_cast<int>(i));
        item->setData(0, kRoleInLibrary, in_lib);
        item->setData(0, kRoleYearText, year_str);
        item->setText(0, in_lib ? QStringLiteral("In Lib\n%1").arg(year_str) : year_str);
        item->setTextAlignment(0, Qt::AlignHCenter | Qt::AlignTop);
        item->setText(1, display);

        const QString ref_doi = effective_ref_doi(ref);
        if (in_lib) {
            item->setToolTip(1, QStringLiteral("In Library — double-click to select document"));
        } else if (!ref_doi.isEmpty() || !ref.arxiv_id.isEmpty()) {
            item->setToolTip(1, QStringLiteral("Double-click to open link in browser"));
        }
        ++shown_count;
    }

    summary_label_->setText(QStringLiteral("%1 references (%2 in library)%3")
                                .arg(references_.size())
                                .arg(total_in_lib)
                                .arg(shown_count == static_cast<int>(references_.size())
                                         ? QString()
                                         : QStringLiteral("  |  showing %1").arg(shown_count)));

    if (shown_count == 0) {
        tree_->hide();
        empty_label_->setText(QStringLiteral("No references match the current filter."));
        empty_label_->show();
    } else {
        empty_label_->hide();
        tree_->show();
    }
}

const PaperReference* PaperReferencesWidget::ref_for_item(const QTreeWidgetItem* item) const noexcept {
    if (item == nullptr) {
        return nullptr;
    }
    bool ok = false;
    const int idx = item->data(0, kRoleRefIndex).toInt(&ok);
    if (!ok || idx < 0 || static_cast<std::size_t>(idx) >= references_.size()) {
        return nullptr;
    }
    return &references_[static_cast<std::size_t>(idx)];
}

void PaperReferencesWidget::activate_item(QTreeWidgetItem* item) {
    const PaperReference* ref = ref_for_item(item);
    if (ref == nullptr) {
        return;
    }
    if (!ref->resolved_document_id.isEmpty()) {
        emit select_paper_requested(ref->resolved_document_id);
        return;
    }
    if (!resolve_non_pdf_on_double_click_) {
        emit status_message(
            QStringLiteral("Reference is not in library (double-click lookup disabled)."));
        return;
    }
    const QString ref_doi = effective_ref_doi(*ref);
    if (!ref_doi.isEmpty()) {
        QDesktopServices::openUrl(QUrl(resolve_doi_url(ref_doi, doi_resolver_)));
        return;
    }
    if (!ref->arxiv_id.isEmpty()) {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://arxiv.org/abs/") + ref->arxiv_id));
        return;
    }
    if (!ref->title.isEmpty()) {
        QStringList terms;
        terms << ref->title.trimmed();
        if (!ref->authors_display.trimmed().isEmpty()) {
            terms << ref->authors_display.trimmed();
        }
        if (ref->year.has_value() && *ref->year > 0) {
            terms << QString::number(*ref->year);
        }
        const QUrl url(QStringLiteral("https://duckduckgo.com/?q=") +
                       QString::fromUtf8(QUrl::toPercentEncoding(terms.join(QLatin1Char(' ')))));
        QDesktopServices::openUrl(url);
        emit status_message(QStringLiteral("Searching DuckDuckGo for reference…"));
    }
}

void PaperReferencesWidget::show_context_menu(const QPoint& pos) {
    QTreeWidgetItem* item = tree_->itemAt(pos);
    const PaperReference* ref = ref_for_item(item);
    if (ref == nullptr) {
        return;
    }
    // Snapshot by value before menu.exec() spins a nested event loop, during which
    // set_references()/clear() can invalidate pointers into references_.
    const PaperReference ref_copy = *ref;

    QMenu menu(this);
    QAction* select_act = nullptr;
    QAction* open_tab_act = nullptr;
    QAction* open_ext_act = nullptr;
    if (!ref_copy.resolved_document_id.isEmpty()) {
        select_act = menu.addAction(QStringLiteral("Select in Library"));
        open_tab_act = menu.addAction(QStringLiteral("Open in New Tab"));
        open_ext_act = menu.addAction(QStringLiteral("Open in External Viewer"));
        menu.addSeparator();
    }

    const QString ref_doi = effective_ref_doi(ref_copy);
    QAction* open_doi_act = nullptr;
    QAction* copy_doi_act = nullptr;
    if (!ref_doi.isEmpty()) {
        open_doi_act = menu.addAction(QStringLiteral("Open DOI in Browser"));
        copy_doi_act = menu.addAction(QStringLiteral("Copy DOI"));
    }

    QAction* open_arxiv_act = nullptr;
    QAction* copy_arxiv_act = nullptr;
    if (!ref_copy.arxiv_id.isEmpty()) {
        open_arxiv_act = menu.addAction(QStringLiteral("Open arXiv in Browser"));
        copy_arxiv_act = menu.addAction(QStringLiteral("Copy arXiv ID"));
    }

    if (open_doi_act != nullptr || open_arxiv_act != nullptr) {
        menu.addSeparator();
    }

    QAction* copy_ref_act = menu.addAction(QStringLiteral("Copy Reference Text"));
    QAction* search_title_act = nullptr;
    QAction* search_ddg_act = nullptr;
    if (!ref_copy.title.isEmpty()) {
        search_title_act = menu.addAction(QStringLiteral("Search Title in Library"));
        search_ddg_act = menu.addAction(QStringLiteral("Search on DuckDuckGo"));
    }

    QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
    if (chosen == nullptr) {
        return;
    }
    if (chosen == select_act) {
        emit select_paper_requested(ref_copy.resolved_document_id);
    } else if (chosen == open_tab_act) {
        emit open_paper_in_tab_requested(ref_copy.resolved_document_id);
    } else if (chosen == open_ext_act) {
        emit open_paper_external_requested(ref_copy.resolved_document_id);
    } else if (chosen == open_doi_act) {
        QDesktopServices::openUrl(QUrl(resolve_doi_url(ref_doi, doi_resolver_)));
    } else if (chosen == copy_doi_act) {
        QApplication::clipboard()->setText(ref_doi);
        emit status_message(QStringLiteral("Copied DOI"));
    } else if (chosen == open_arxiv_act) {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://arxiv.org/abs/") + ref_copy.arxiv_id));
    } else if (chosen == copy_arxiv_act) {
        QApplication::clipboard()->setText(ref_copy.arxiv_id);
        emit status_message(QStringLiteral("Copied arXiv ID"));
    } else if (chosen == copy_ref_act) {
        QApplication::clipboard()->setText(build_ref_copy_text(ref_copy));
        emit status_message(QStringLiteral("Copied reference text"));
    } else if (chosen == search_title_act) {
        emit search_title_requested(ref_copy.title);
    } else if (chosen == search_ddg_act) {
        QStringList terms;
        terms << ref_copy.title.trimmed();
        if (!ref_copy.authors_display.trimmed().isEmpty()) {
            terms << ref_copy.authors_display.trimmed();
        }
        if (ref_copy.year.has_value() && *ref_copy.year > 0) {
            terms << QString::number(*ref_copy.year);
        }
        const QUrl url(QStringLiteral("https://duckduckgo.com/?q=") +
                       QString::fromUtf8(QUrl::toPercentEncoding(terms.join(QLatin1Char(' ')))));
        QDesktopServices::openUrl(url);
        emit status_message(QStringLiteral("Searching DuckDuckGo for reference…"));
    }
}

void PaperReferencesWidget::set_doi_resolver(const QString& resolver) {
    doi_resolver_ = normalize_doi_resolver(resolver);
}

void PaperReferencesWidget::set_resolve_non_pdf_on_double_click(bool enabled) {
    resolve_non_pdf_on_double_click_ = enabled;
}

void PaperReferencesWidget::apply_font(const QFont& base_font) {
    setFont(base_font);
    filter_edit_->setFont(base_font);
    in_library_btn_->setFont(base_font);
    if (resolve_dois_btn_ != nullptr) {
        resolve_dois_btn_->setFont(base_font);
    }
    summary_label_->setFont(base_font);
    tree_->setFont(base_font);
    tree_->header()->setFont(base_font);
    empty_label_->setFont(base_font);
    const QFontMetrics fm(base_font);
    tree_->setColumnWidth(0, std::max(68, fm.horizontalAdvance(QStringLiteral("In Lib")) + 24));
}

int PaperReferencesWidget::count_unresolved_doi_refs() const {
    int count = 0;
    for (const PaperReference& ref : references_) {
        if (ref.title.trimmed().isEmpty() && !ref.doi.trimmed().isEmpty()) {
            ++count;
        }
    }
    return count;
}

void PaperReferencesWidget::update_resolve_button() {
    if (resolve_dois_btn_ == nullptr) {
        return;
    }
    if (resolution_in_progress_) {
        resolve_dois_btn_->setEnabled(false);
        resolve_dois_btn_->setText(QStringLiteral("Resolving DOIs..."));
        resolve_dois_btn_->show();
        return;
    }
    const int unresolved = count_unresolved_doi_refs();
    if (unresolved > 0) {
        resolve_dois_btn_->setEnabled(true);
        resolve_dois_btn_->setText(QStringLiteral("Resolve %1 DOIs").arg(unresolved));
        resolve_dois_btn_->show();
    } else {
        resolve_dois_btn_->hide();
    }
}

void PaperReferencesWidget::abort_active_resolution() {
    ++resolve_generation_;
    if (crossref_step_timer_ != nullptr) {
        crossref_step_timer_->stop();
    }
    pending_crossref_dois_.clear();
    if (active_reply_ != nullptr) {
        QNetworkReply* reply = active_reply_;
        active_reply_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    resolution_in_progress_ = false;
}

void PaperReferencesWidget::apply_resolved_metadata(
    const std::vector<ResolvedRefMetadata>& resolved,
    bool persist_to_db) {
    if (resolved.empty()) {
        return;
    }

    for (const ResolvedRefMetadata& item : resolved) {
        const QString item_doi = normalize_doi(item.doi);
        if (item_doi.isEmpty()) {
            continue;
        }
        for (PaperReference& ref : references_) {
            if (normalize_doi(ref.doi).compare(item_doi, Qt::CaseInsensitive) != 0) {
                continue;
            }
            if (ref.title.trimmed().isEmpty() && !item.title.trimmed().isEmpty()) {
                ref.title = item.title.trimmed();
            }
            if (ref.authors_display.trimmed().isEmpty() &&
                !item.authors_display.trimmed().isEmpty()) {
                ref.authors_display = item.authors_display.trimmed();
            }
            if (!ref.year.has_value() && item.year.has_value()) {
                ref.year = item.year;
            }
            if (ref.venue.trimmed().isEmpty() && !item.venue.trimmed().isEmpty()) {
                ref.venue = item.venue.trimmed();
            }
        }
    }

    if (persist_to_db && !db_path_.empty()) {
        const auto db_res = Database::update_references_by_doi(db_path_, resolved);
        if (!db_res) {
            emit status_message(
                QStringLiteral("Failed to persist resolved reference metadata: %1")
                    .arg(QString::fromStdString(db_res.error())));
        }
    }
    update_resolve_button();
}

void PaperReferencesWidget::start_doi_resolution(bool manual_trigger) {
    if (resolution_in_progress_ || nam_ == nullptr) {
        return;
    }

    auto collect_batch = [this](bool ignore_attempted) {
        std::vector<QString> batch;
        QSet<QString> seen;
        for (const PaperReference& ref : references_) {
            if (!ref.title.trimmed().isEmpty() || ref.doi.trimmed().isEmpty()) {
                continue;
            }
            const QString norm = normalize_doi(ref.doi);
            if (!is_valid_doi(norm)) {
                continue;
            }
            const QString key = norm.toLower();
            if (seen.contains(key)) {
                continue;
            }
            if (!ignore_attempted && attempted_dois_.contains(key)) {
                continue;
            }
            seen.insert(key);
            batch.push_back(norm);
            if (batch.size() >= 50) {
                break;
            }
        }
        return batch;
    };

    std::vector<QString> batch_dois = collect_batch(false);
    if (batch_dois.empty() && manual_trigger) {
        batch_dois = collect_batch(true);
    }
    if (batch_dois.empty()) {
        update_resolve_button();
        return;
    }

    for (const QString& d : batch_dois) {
        attempted_dois_.insert(d.toLower());
    }

    resolution_in_progress_ = true;
    update_resolve_button();
    const std::uint64_t generation = ++resolve_generation_;

    QStringList oa_filters;
    oa_filters.reserve(static_cast<qsizetype>(batch_dois.size()));
    for (const QString& d : batch_dois) {
        oa_filters.append(QStringLiteral("https://doi.org/") +
                          QString::fromUtf8(QUrl::toPercentEncoding(d, "/")));
    }

    const QString url_str =
        QStringLiteral("https://api.openalex.org/works?filter=doi:%1&per-page=50"
                       "&select=doi,title,publication_year,authorships,primary_location,abstract_inverted_index")
            .arg(oa_filters.join(QLatin1Char('|')));
    QUrl oa_url(url_str);
    const ResolvedSecret oa_secret = SecretStore::resolve_openalex_api_key();
    if (!oa_secret.value.isEmpty()) {
        QUrlQuery q(oa_url);
        q.addQueryItem(QStringLiteral("api_key"), oa_secret.value);
        oa_url.setQuery(q);
    }
    QNetworkRequest req{oa_url};
    req.setRawHeader(
        "User-Agent",
        "Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)");
    req.setTransferTimeout(15000);

    after_shared_rate_limit(
        QStringLiteral("openalex"), kOpenAlexSpacing, this,
        [this, req, generation, batch_dois, oa_key = oa_secret.value]() {
            if (generation == resolve_generation_) {
                send_openalex_batch(req, generation, batch_dois, oa_key);
            }
        });
}

void PaperReferencesWidget::send_openalex_batch(const QNetworkRequest& request,
                                                std::uint64_t generation,
                                                const std::vector<QString>& batch_dois,
                                                const QString& oa_key) {
    QNetworkReply* reply = nam_->get(request);
    active_reply_ = reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, generation, batch_dois, oa_key]() {
        if (generation != resolve_generation_) {
            reply->deleteLater();
            return;
        }
        if (active_reply_ == reply) {
            active_reply_ = nullptr;
        }
        const int http_status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = (reply->error() == QNetworkReply::NoError);
        const QByteArray payload = ok ? reply->readAll() : QByteArray{};
        reply->deleteLater();

        if (!ok && http_status == 429 && !oa_key.isEmpty()) {
            SecretStore::report_key_rate_limited(ApiService::OpenAlex, oa_key, 65);
        }

        if (ok) {
            const std::vector<ResolvedRefMetadata> resolved =
                parse_openalex_works_batch_json(payload);
            if (!resolved.empty()) {
                apply_resolved_metadata(resolved, !db_path_.empty());
                if (isVisible()) {
                    tree_dirty_ = false;
                    rebuild_tree();
                } else {
                    tree_dirty_ = true;
                }
            }
        }

        pending_crossref_dois_.clear();
        for (const QString& d : batch_dois) {
            bool still_unresolved = false;
            for (const PaperReference& ref : references_) {
                if (ref.title.trimmed().isEmpty() && !ref.doi.trimmed().isEmpty() &&
                    normalize_doi(ref.doi).compare(d, Qt::CaseInsensitive) == 0) {
                    still_unresolved = true;
                    break;
                }
            }
            if (still_unresolved) {
                pending_crossref_dois_.push_back(d);
                if (pending_crossref_dois_.size() >= 10) {
                    break;
                }
            }
        }

        if (!pending_crossref_dois_.empty() && crossref_step_timer_ != nullptr) {
            crossref_step_timer_->start(250);
        } else {
            resolution_in_progress_ = false;
            update_resolve_button();
        }
    });
}

void PaperReferencesWidget::start_next_crossref_step(std::uint64_t generation) {
    if (generation != resolve_generation_ || nam_ == nullptr) {
        return;
    }
    if (pending_crossref_dois_.empty()) {
        resolution_in_progress_ = false;
        update_resolve_button();
        return;
    }

    const QString doi = pending_crossref_dois_.front();
    pending_crossref_dois_.erase(pending_crossref_dois_.begin());

    const QString url_str = QStringLiteral("https://api.crossref.org/works/") +
                            QString::fromUtf8(QUrl::toPercentEncoding(doi, "/"));
    QNetworkRequest req{QUrl(url_str)};
    req.setRawHeader(
        "User-Agent",
        "Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)");
    req.setTransferTimeout(15000);

    QNetworkReply* reply = nam_->get(req);
    active_reply_ = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, doi]() {
        if (generation != resolve_generation_) {
            reply->deleteLater();
            return;
        }
        if (active_reply_ == reply) {
            active_reply_ = nullptr;
        }
        const bool ok = (reply->error() == QNetworkReply::NoError);
        const QByteArray payload = ok ? reply->readAll() : QByteArray{};
        reply->deleteLater();

        if (ok) {
            const auto parsed = parse_crossref_work_json(payload);
            if (parsed.has_value()) {
                const ResolvedRefMetadata item = crossref_work_to_resolved(*parsed, doi);
                if (!item.title.isEmpty() || !item.authors_display.isEmpty() ||
                    item.year.has_value() || !item.venue.isEmpty()) {
                    apply_resolved_metadata({item}, !db_path_.empty());
                    if (isVisible()) {
                        tree_dirty_ = false;
                        rebuild_tree();
                    } else {
                        tree_dirty_ = true;
                    }
                }
            }
        }

        if (!pending_crossref_dois_.empty() && crossref_step_timer_ != nullptr) {
            crossref_step_timer_->start(250);
        } else {
            resolution_in_progress_ = false;
            update_resolve_button();
        }
    });
}

}  // namespace mouse
