#include "paper_references_widget.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QStringList>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace mouse {

namespace {

constexpr int kRoleRefIndex = Qt::UserRole;

[[nodiscard]] QString build_ref_display_text(const PaperReference& ref) {
    QString text;
    if (!ref.authors_display.isEmpty()) {
        text.append(ref.authors_display);
    }
    if (!ref.title.isEmpty()) {
        if (!text.isEmpty()) {
            text.append(QStringLiteral("\n"));
        }
        text.append(ref.title);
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
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto* filter_row = new QHBoxLayout();
    filter_row->setSpacing(6);

    filter_edit_ = new QLineEdit(this);
    filter_edit_->setClearButtonEnabled(true);
    filter_edit_->setPlaceholderText(QStringLiteral("Filter references..."));

    in_library_btn_ = new QToolButton(this);
    in_library_btn_->setObjectName(QStringLiteral("scopeButton"));
    in_library_btn_->setText(QStringLiteral("In Library"));
    in_library_btn_->setCheckable(true);
    in_library_btn_->setFocusPolicy(Qt::NoFocus);
    in_library_btn_->setToolTip(QStringLiteral("Show only references present in your library"));

    filter_row->addWidget(filter_edit_, 1);
    filter_row->addWidget(in_library_btn_);
    root->addLayout(filter_row);

    summary_label_ = new QLabel(QStringLiteral("0 references"), this);
    summary_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    root->addWidget(summary_label_);

    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(2);
    tree_->setHeaderLabels({QStringLiteral("Ref"), QStringLiteral("Reference")});
    tree_->setRootIsDecorated(false);
    tree_->setAlternatingRowColors(true);
    tree_->setWordWrap(true);
    tree_->setUniformRowHeights(false);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->header()->setStretchLastSection(true);
    tree_->setColumnWidth(0, 72);
    root->addWidget(tree_, 1);

    empty_label_ = new QLabel(QStringLiteral("No parsed references for this paper."), this);
    empty_label_->setObjectName(QStringLiteral("detailsEmptyLabel"));
    empty_label_->setAlignment(Qt::AlignCenter);
    root->addWidget(empty_label_, 1);

    connect(filter_edit_, &QLineEdit::textChanged, this, [this]() { rebuild_tree(); });
    connect(in_library_btn_, &QToolButton::toggled, this, [this]() { rebuild_tree(); });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem* item, int) { activate_item(item); });
    connect(tree_, &QTreeWidget::itemActivated, this,
            [this](QTreeWidgetItem* item, int) { activate_item(item); });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this,
            &PaperReferencesWidget::show_context_menu);

    clear();
}

void PaperReferencesWidget::set_references(std::vector<PaperReference> refs) {
    references_ = std::move(refs);
    rebuild_tree();
}

void PaperReferencesWidget::clear() {
    references_.clear();
    tree_->clear();
    tree_->hide();
    empty_label_->setText(QStringLiteral("Select a paper to view references."));
    empty_label_->show();
    summary_label_->setText(QStringLiteral("0 references"));
}

void PaperReferencesWidget::rebuild_tree() {
    tree_->clear();

    if (references_.empty()) {
        tree_->hide();
        empty_label_->setText(QStringLiteral("No parsed references for this paper."));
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
        const QString year_str = ref.year.has_value() ? QString::number(*ref.year) : QStringLiteral("-");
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
        item->setText(0, in_lib ? QStringLiteral("[Lib]\n%1").arg(year_str) : year_str);
        item->setTextAlignment(0, Qt::AlignHCenter | Qt::AlignTop);
        item->setText(1, display);

        if (in_lib) {
            QFont f = tree_->font();
            f.setBold(true);
            item->setFont(0, f);
            item->setToolTip(1, QStringLiteral("In Library — double-click to select paper"));
        } else if (!ref.doi.isEmpty() || !ref.arxiv_id.isEmpty()) {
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
    if (!ref->doi.isEmpty()) {
        const QString url = ref->doi.startsWith(QStringLiteral("http"), Qt::CaseInsensitive)
                                ? ref->doi
                                : (QStringLiteral("https://doi.org/") + ref->doi);
        QDesktopServices::openUrl(QUrl(url));
        return;
    }
    if (!ref->arxiv_id.isEmpty()) {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://arxiv.org/abs/") + ref->arxiv_id));
        return;
    }
    if (!ref->title.isEmpty()) {
        emit search_title_requested(ref->title);
    }
}

void PaperReferencesWidget::show_context_menu(const QPoint& pos) {
    QTreeWidgetItem* item = tree_->itemAt(pos);
    const PaperReference* ref = ref_for_item(item);
    if (ref == nullptr) {
        return;
    }

    QMenu menu(this);
    QAction* select_act = nullptr;
    QAction* open_tab_act = nullptr;
    QAction* open_ext_act = nullptr;
    if (!ref->resolved_document_id.isEmpty()) {
        select_act = menu.addAction(QStringLiteral("Select in Library"));
        open_tab_act = menu.addAction(QStringLiteral("Open in New Tab"));
        open_ext_act = menu.addAction(QStringLiteral("Open in External Viewer"));
        menu.addSeparator();
    }

    QAction* open_doi_act = nullptr;
    QAction* copy_doi_act = nullptr;
    if (!ref->doi.isEmpty()) {
        open_doi_act = menu.addAction(QStringLiteral("Open DOI in Browser"));
        copy_doi_act = menu.addAction(QStringLiteral("Copy DOI"));
    }

    QAction* open_arxiv_act = nullptr;
    QAction* copy_arxiv_act = nullptr;
    if (!ref->arxiv_id.isEmpty()) {
        open_arxiv_act = menu.addAction(QStringLiteral("Open arXiv in Browser"));
        copy_arxiv_act = menu.addAction(QStringLiteral("Copy arXiv ID"));
    }

    if (open_doi_act != nullptr || open_arxiv_act != nullptr) {
        menu.addSeparator();
    }

    QAction* copy_ref_act = menu.addAction(QStringLiteral("Copy Reference Text"));
    QAction* search_title_act = nullptr;
    if (!ref->title.isEmpty()) {
        search_title_act = menu.addAction(QStringLiteral("Search Title in Library"));
    }

    QAction* chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
    if (chosen == nullptr) {
        return;
    }
    if (chosen == select_act) {
        emit select_paper_requested(ref->resolved_document_id);
    } else if (chosen == open_tab_act) {
        emit open_paper_in_tab_requested(ref->resolved_document_id);
    } else if (chosen == open_ext_act) {
        emit open_paper_external_requested(ref->resolved_document_id);
    } else if (chosen == open_doi_act) {
        const QString url = ref->doi.startsWith(QStringLiteral("http"), Qt::CaseInsensitive)
                                ? ref->doi
                                : (QStringLiteral("https://doi.org/") + ref->doi);
        QDesktopServices::openUrl(QUrl(url));
    } else if (chosen == copy_doi_act) {
        QApplication::clipboard()->setText(ref->doi);
        emit status_message(QStringLiteral("Copied DOI"));
    } else if (chosen == open_arxiv_act) {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://arxiv.org/abs/") + ref->arxiv_id));
    } else if (chosen == copy_arxiv_act) {
        QApplication::clipboard()->setText(ref->arxiv_id);
        emit status_message(QStringLiteral("Copied arXiv ID"));
    } else if (chosen == copy_ref_act) {
        QApplication::clipboard()->setText(build_ref_copy_text(*ref));
        emit status_message(QStringLiteral("Copied reference text"));
    } else if (chosen == search_title_act) {
        emit search_title_requested(ref->title);
    }
}

void PaperReferencesWidget::apply_font(const QFont& base_font) {
    setFont(base_font);
    filter_edit_->setFont(base_font);
    in_library_btn_->setFont(base_font);
    summary_label_->setFont(base_font);
    tree_->setFont(base_font);
    tree_->header()->setFont(base_font);
    empty_label_->setFont(base_font);
    const QFontMetrics fm(base_font);
    tree_->setColumnWidth(0, std::max(64, fm.horizontalAdvance(QStringLiteral("[Lib]")) + 24));
}

}  // namespace mouse
