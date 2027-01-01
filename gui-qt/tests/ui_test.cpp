#include "api_keys_dialog.hpp"
#include "icons.hpp"
#include "link_label_settings.hpp"
#include "onboarding_dialog.hpp"
#include "paper_details_widget.hpp"
#include "paper_references_widget.hpp"
#include "paper_table_model.hpp"
#include "search_chip_bar.hpp"
#include "search_completer_popup.hpp"
#include "search_filter_popover.hpp"
#include "shared_rate_limit.hpp"
#include "theme.hpp"
#include "topic_map_widget.hpp"
#include "workspace_tab_widget.hpp"

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QFrame>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTabBar>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#define MOUSE_CHECK(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << "Check failed: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << "\n";                                                          \
            std::abort();                                                               \
        }                                                                               \
    } while (false)

namespace {

void test_paper_details_family_tree_button(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);
    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(410, 560);
    details_widget.show();

    QPushButton* button = nullptr;
    for (QPushButton* candidate : details_widget.findChildren<QPushButton*>()) {
        if (candidate->text() == QStringLiteral("Family Tree")) {
            button = candidate;
        }
    }
    MOUSE_CHECK(button != nullptr);
    MOUSE_CHECK(!button->isVisible());
    QString requested;
    QObject::connect(&details_widget, &mouse::PaperDetailsWidget::family_tree_requested,
                     [&requested](const QString& id) { requested = id; });

    // A paper that needs review shows the most badges and buttons; nothing may be squeezed.
    mouse::PaperDetails d;
    d.id = QStringLiteral("doc1");
    d.title = QStringLiteral("A paper");
    d.document_type = QStringLiteral("conference_paper");
    d.enrichment_status = mouse::EnrichmentStatus::Unresolved;
    details_widget.set_details(d);
    for (int i = 0; i < 6; ++i) {
        QCoreApplication::processEvents();
    }
    MOUSE_CHECK(button->isVisible());
    MOUSE_CHECK(button->width() >= button->sizeHint().width());
    button->click();
    MOUSE_CHECK(requested == QStringLiteral("doc1"));
}

void test_paper_details_no_clipping_at_zoom_3(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(410, 560);
    QFont zoomed = mouse::ThemeManager::instance().ui_font(13.0);
    details_widget.apply_font(zoomed);

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc1");
    d.document_type = QStringLiteral("preprint");
    d.title = QStringLiteral("Polynomial curvelets on higher-dimensional spheres");
    d.authors = {mouse::AuthorName{QStringLiteral("Frederic"), QStringLiteral("Schoppert")}};
    d.venue = QStringLiteral("Mathematical Foundations of Computing");
    d.year = 2027;
    d.publisher = QStringLiteral("American Institute of Mathematical Sciences (AIMS)");
    d.doi = QStringLiteral("10.3934/mfc.2026.100347");
    d.arxiv_id = QStringLiteral("2603.12825v1");
    d.keywords = QStringLiteral("math.CA, math.FA");
    d.keyword_list = {QStringLiteral("math.CA"), QStringLiteral("math.FA")};
    d.file_name = QStringLiteral("2603.12825v1.pdf");
    d.file_path = QStringLiteral("~/Articles/2603.12825v1.pdf");
    d.abstract_text = QStringLiteral(
        "We construct polynomial curvelet frames on higher-dimensional spheres and prove sharp "
        "approximation properties for functions with directional singularities.");

    details_widget.set_details(d);
    details_widget.show();
    for (int i = 0; i < 6; ++i) {
        QCoreApplication::processEvents();
    }

    bool checked_venue = false;
    bool checked_pub = false;
    for (QLabel* lbl : details_widget.findChildren<QLabel*>()) {
        if (lbl->objectName() != QStringLiteral("detailsValueLabel")) {
            continue;
        }
        const QString txt = lbl->text();
        if (txt.contains(QStringLiteral("Mathematical Foundations of Computing"))) {
            checked_venue = true;
            MOUSE_CHECK(lbl->width() >= 180);
            MOUSE_CHECK(lbl->height() >= lbl->heightForWidth(lbl->width()));
        } else if (txt.contains(QStringLiteral("American Institute of Mathematical Sciences"))) {
            checked_pub = true;
            MOUSE_CHECK(lbl->width() >= 180);
            MOUSE_CHECK(lbl->height() >= lbl->heightForWidth(lbl->width()));
        }
    }
    MOUSE_CHECK(checked_venue);
    MOUSE_CHECK(checked_pub);

    QWidget* vp = details_widget.viewport();
    MOUSE_CHECK(vp != nullptr);
    auto* meta_card = details_widget.findChild<QFrame*>(QStringLiteral("inspectorCard"));
    MOUSE_CHECK(meta_card != nullptr);
    MOUSE_CHECK(meta_card->width() <= vp->width());

    auto* primary_btn = details_widget.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    MOUSE_CHECK(primary_btn == nullptr);

    auto* cite_btn = details_widget.findChild<QPushButton*>(QStringLiteral("secondaryButton"));
    MOUSE_CHECK(cite_btn != nullptr);
    MOUSE_CHECK(cite_btn->isVisible());
    const QPoint cite_br = cite_btn->mapTo(vp, cite_btn->rect().bottomRight());
    MOUSE_CHECK(cite_br.x() <= vp->width());

    const auto icon_btns = details_widget.findChildren<QToolButton*>(QStringLiteral("iconButton"));
    MOUSE_CHECK(icon_btns.size() == 6);
    for (const QToolButton* btn : icon_btns) {
        const QPoint br = btn->mapTo(vp, btn->rect().bottomRight());
        MOUSE_CHECK(br.x() <= vp->width());
    }
}

void test_table_delegate_preserves_zoomed_font(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);

    mouse::PaperTableModel model;
    mouse::Paper p;
    p.id = QStringLiteral("p1");
    p.year = 2027;
    p.authors = QStringLiteral("Frederic Schoppert");
    p.title = QStringLiteral("Polynomial curvelets on higher-dimensional spheres");
    p.venue = QStringLiteral("Mathematical Foundations of Computing");
    model.set_papers({p});

    QTableView view;
    view.setModel(&model);
    auto* delegate = new mouse::PaperItemDelegate(&view);
    view.setItemDelegate(delegate);

    QFont zoomed = mouse::ThemeManager::instance().ui_font(13.0);
    view.setFont(zoomed);

    for (int col : {mouse::PaperTableModel::ColYear,
                    mouse::PaperTableModel::ColAuthors,
                    mouse::PaperTableModel::ColTitle,
                    mouse::PaperTableModel::ColVenue,
                    mouse::PaperTableModel::ColAdded}) {
        QStyleOptionViewItem opt;
        opt.font = view.font();
        opt.widget = &view;
        delegate->initStyleOption(&opt, model.index(0, col));
        MOUSE_CHECK(opt.font.pointSizeF() == 13.0);
        MOUSE_CHECK(!model.data(model.index(0, col), Qt::FontRole).isValid());
    }
}

void test_paper_details_live_resize_reflow(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(420, 560);
    details_widget.apply_font(mouse::ThemeManager::instance().ui_font(13.0));

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_live");
    d.document_type = QStringLiteral("journal_article");
    d.title = QStringLiteral("Adaptive harmonic analysis on spherical domains and directional frames");
    d.authors = {mouse::AuthorName{QStringLiteral("Frederic"), QStringLiteral("Schoppert")}};
    d.venue = QStringLiteral("Mathematical Foundations of Computing");
    d.year = 2027;
    d.publisher = QStringLiteral("American Institute of Mathematical Sciences (AIMS)");
    d.doi = QStringLiteral("10.3934/mfc.2026.100347");
    d.abstract_text = QStringLiteral(
        "Longer abstract paragraph used to verify that live splitter resize defers expensive "
        "wrapping during drag and reflows cleanly upon release.");
    details_widget.set_details(d);
    details_widget.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    details_widget.set_live_resize_active(true);
    for (int w : {320, 500, 380}) {
        details_widget.resize(w, 560);
        QCoreApplication::processEvents();
    }
    details_widget.set_live_resize_active(false);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    QWidget* vp = details_widget.viewport();
    MOUSE_CHECK(vp != nullptr);
    auto* meta_card = details_widget.findChild<QFrame*>(QStringLiteral("inspectorCard"));
    MOUSE_CHECK(meta_card != nullptr);
    MOUSE_CHECK(meta_card->width() <= vp->width());
    for (QLabel* lbl : details_widget.findChildren<QLabel*>()) {
        if (lbl->objectName() == QStringLiteral("detailsValueLabel") && lbl->isVisible() &&
            !lbl->text().isEmpty()) {
            MOUSE_CHECK(lbl->height() >= lbl->heightForWidth(lbl->width()));
        }
    }

    QWidget* content = details_widget.widget();
    MOUSE_CHECK(content != nullptr);
    const int baseline_h = content->height();
    for (int h : {360, 480}) {
        details_widget.resize(380, h);
        QCoreApplication::processEvents();
        MOUSE_CHECK(content->height() >= baseline_h || content->height() >= vp->height());
    }
}

void test_paper_references_lazy_hidden_build(QApplication& /*app*/) {
    mouse::PaperReferencesWidget refs_widget;
    auto* tree = refs_widget.findChild<QTreeWidget*>();
    MOUSE_CHECK(tree != nullptr);

    std::vector<mouse::PaperReference> refs;
    for (int i = 0; i < 3; ++i) {
        mouse::PaperReference r;
        r.authors_display = QStringLiteral("Author %1").arg(i);
        r.title = QStringLiteral("Reference Paper Title %1").arg(i);
        r.year = 2020 + i;
        refs.push_back(std::move(r));
    }

    refs_widget.set_references(refs);
    QCoreApplication::processEvents();
    MOUSE_CHECK(tree->topLevelItemCount() == 0);

    refs_widget.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }
    MOUSE_CHECK(tree->topLevelItemCount() == 3);

    refs_widget.hide();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }
    MOUSE_CHECK(tree->topLevelItemCount() == 0);
}

void test_paper_details_doi_fetching_state(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(420, 560);

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_doi");
    d.document_type = QStringLiteral("journal_article");
    d.title = QStringLiteral("Curvelet frames");
    d.doi = QStringLiteral("10.3934/mfc.2026.100347");
    d.file_name = QStringLiteral("curvelet.pdf");
    d.file_path = QStringLiteral("~/Articles/curvelet.pdf");
    details_widget.set_details(d);
    details_widget.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    QToolButton* doi_search_btn = nullptr;
    for (QToolButton* btn : details_widget.findChildren<QToolButton*>(QStringLiteral("iconButton"))) {
        if (btn->property("role").toString() == QStringLiteral("doiSearch")) {
            doi_search_btn = btn;
            break;
        }
    }
    MOUSE_CHECK(doi_search_btn != nullptr);

    MOUSE_CHECK(doi_search_btn->isEnabled());
    MOUSE_CHECK(doi_search_btn->toolTip().contains(QStringLiteral("Search CrossRef")));
    MOUSE_CHECK(!doi_search_btn->icon().isNull());

    details_widget.set_doi_fetching(true);
    MOUSE_CHECK(!doi_search_btn->isEnabled());
    MOUSE_CHECK(doi_search_btn->toolTip().contains(QStringLiteral("Fetching")));
    MOUSE_CHECK(!doi_search_btn->icon().isNull());

    details_widget.set_doi_fetching(false);
    MOUSE_CHECK(doi_search_btn->isEnabled());
    MOUSE_CHECK(doi_search_btn->toolTip().contains(QStringLiteral("Search CrossRef")));
    MOUSE_CHECK(!doi_search_btn->icon().isNull());
}

void test_paper_details_global_edit_lock(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(440, 640);

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_edit");
    d.document_type = QStringLiteral("preprint");
    d.title = QStringLiteral("Original Title");
    d.authors = {mouse::AuthorName{QStringLiteral("Alice"), QStringLiteral("Smith")}};
    d.venue = QStringLiteral("arXiv");
    d.year = 2024;
    d.publisher = QStringLiteral("Old Pub");
    d.doi = QStringLiteral("10.1000/orig");
    d.arxiv_id = QStringLiteral("2401.00001");
    d.keywords = QStringLiteral("imaging");
    d.keyword_list = {QStringLiteral("imaging")};
    d.abstract_text = QStringLiteral("Original abstract.");
    d.file_name = QStringLiteral("orig.pdf");
    d.file_path = QStringLiteral("~/Articles/orig.pdf");
    details_widget.set_details(d);
    details_widget.show();
    QCoreApplication::processEvents();

    MOUSE_CHECK(!details_widget.is_edit_unlocked());

    QString captured_id;
    mouse::EditablePaperMetadata captured_meta;
    bool saved_emitted = false;
    QObject::connect(&details_widget, &mouse::PaperDetailsWidget::metadata_save_requested,
                     [&](const QString& id, const mouse::EditablePaperMetadata& m) {
                         saved_emitted = true;
                         captured_id = id;
                         captured_meta = m;
                     });

    QToolButton* lock_btn = nullptr;
    for (QToolButton* btn : details_widget.findChildren<QToolButton*>(QStringLiteral("iconButton"))) {
        if (btn->property("role").toString() == QStringLiteral("editLock")) {
            lock_btn = btn;
            break;
        }
    }
    MOUSE_CHECK(lock_btn != nullptr);
    lock_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(details_widget.is_edit_unlocked());

    auto* combo = details_widget.findChild<QComboBox*>(QStringLiteral("detailsCombo"));
    auto* abs_edit = details_widget.findChild<QPlainTextEdit*>(QStringLiteral("detailsTextEdit"));
    auto* save_btn = details_widget.findChild<QPushButton*>(QStringLiteral("saveEditButton"));
    MOUSE_CHECK(combo != nullptr && combo->isVisible());
    MOUSE_CHECK(!combo->isEditable());
    MOUSE_CHECK(abs_edit != nullptr && abs_edit->isVisible());
    MOUSE_CHECK(save_btn != nullptr && save_btn->isVisible());

    const int type_idx = combo->findData(QStringLiteral("journal_article"));
    MOUSE_CHECK(type_idx >= 0);
    combo->setCurrentIndex(type_idx);
    abs_edit->setPlainText(QStringLiteral("Edited abstract body."));

    for (QLineEdit* ed : details_widget.findChildren<QLineEdit*>()) {
        if (!ed->isVisible()) {
            continue;
        }
        const QString ph = ed->placeholderText();
        if (ph == QStringLiteral("Document title")) {
            ed->setText(QStringLiteral("Edited Paper Title"));
        } else if (ph.startsWith(QStringLiteral("First Last"))) {
            ed->setText(QStringLiteral("Yuting Duan, Paul Sava"));
        } else if (ph.startsWith(QStringLiteral("Journal or conference"))) {
            ed->setText(QStringLiteral("Geophysics"));
        } else if (ph.startsWith(QStringLiteral("Abbreviation"))) {
            ed->setText(QStringLiteral("GEOPHYSICS"));
        } else if (ph.startsWith(QStringLiteral("YYYY"))) {
            ed->setText(QStringLiteral("2025-03"));
        } else if (ph == QStringLiteral("Publisher")) {
            ed->setText(QStringLiteral("SEG"));
        } else if (ph == QStringLiteral("10.xxxx/...")) {
            ed->setText(QStringLiteral("https://doi.org/10.1190/new-doi"));
        } else if (ph.startsWith(QStringLiteral("e.g."))) {
            ed->setText(QStringLiteral("2503.99999"));
        } else if (ph.startsWith(QStringLiteral("comma-separated"))) {
            ed->setText(QStringLiteral("seismic, migration"));
        }
    }

    save_btn->click();
    QCoreApplication::processEvents();

    MOUSE_CHECK(saved_emitted);
    MOUSE_CHECK(captured_id == QStringLiteral("doc_edit"));
    MOUSE_CHECK(captured_meta.title == QStringLiteral("Edited Paper Title"));
    MOUSE_CHECK(captured_meta.document_type == QStringLiteral("journal_article"));
    MOUSE_CHECK(captured_meta.authors.size() == 2);
    MOUSE_CHECK(captured_meta.authors[0].last_name == QStringLiteral("Duan"));
    MOUSE_CHECK(captured_meta.authors[1].last_name == QStringLiteral("Sava"));
    MOUSE_CHECK(captured_meta.year == 2025);
    MOUSE_CHECK(captured_meta.publication_date == QStringLiteral("2025-03"));
    MOUSE_CHECK(captured_meta.venue == QStringLiteral("Geophysics"));
    MOUSE_CHECK(captured_meta.venue_short == QStringLiteral("GEOPHYSICS"));
    MOUSE_CHECK(captured_meta.publisher == QStringLiteral("SEG"));
    MOUSE_CHECK(captured_meta.doi == QStringLiteral("10.1190/new-doi"));
    MOUSE_CHECK(captured_meta.arxiv_id == QStringLiteral("2503.99999"));
    MOUSE_CHECK(captured_meta.keywords.size() == 2);
    MOUSE_CHECK(captured_meta.abstract_text == QStringLiteral("Edited abstract body."));

    // Cancel re-locks and hides editors.
    auto* cancel_btn = details_widget.findChild<QPushButton*>(QStringLiteral("ghostButton"));
    MOUSE_CHECK(cancel_btn != nullptr && cancel_btn->isVisible());
    cancel_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(!details_widget.is_edit_unlocked());
    MOUSE_CHECK(!save_btn->isVisible());
}

void test_table_model_no_tooltips(QApplication& /*app*/) {
    mouse::PaperTableModel model;
    mouse::Paper p;
    p.id = QStringLiteral("p_tip");
    p.year = 2026;
    p.authors = QStringLiteral("Alice Smith");
    p.title = QStringLiteral("A Very Long Research Paper Title");
    p.venue = QStringLiteral("Geophysics");
    p.similarity = 0.87;
    model.set_papers({p});

    for (int col = 0; col < mouse::PaperTableModel::ColCount; ++col) {
        MOUSE_CHECK(!model.data(model.index(0, col), Qt::ToolTipRole).isValid());
    }
    MOUSE_CHECK(model.headerData(mouse::PaperTableModel::ColAdded, Qt::Horizontal, Qt::DisplayRole)
                    .toString() == QStringLiteral("Added"));
    MOUSE_CHECK(model.data(model.index(0, mouse::PaperTableModel::ColAdded), Qt::DisplayRole)
                    .toString() == QStringLiteral("-"));

    mouse::Paper p_old;
    p_old.id = QStringLiteral("p_old");
    p_old.title = QStringLiteral("Older");
    p_old.created_at = QStringLiteral("2026-10-13 06:14:39");
    mouse::Paper p_new;
    p_new.id = QStringLiteral("p_new");
    p_new.title = QStringLiteral("Newer");
    p_new.created_at = QStringLiteral("2026-12-22 01:30:01");
    mouse::Paper p_empty;
    p_empty.id = QStringLiteral("p_empty");
    p_empty.title = QStringLiteral("Missing");
    model.set_papers({p_old, p_empty, p_new});
    model.sort(mouse::PaperTableModel::ColAdded, Qt::DescendingOrder);
    MOUSE_CHECK(model.paper_at(0)->id == QStringLiteral("p_new"));
    MOUSE_CHECK(model.paper_at(1)->id == QStringLiteral("p_old"));
    MOUSE_CHECK(model.paper_at(2)->id == QStringLiteral("p_empty"));
    model.sort(mouse::PaperTableModel::ColAdded, Qt::AscendingOrder);
    MOUSE_CHECK(model.paper_at(0)->id == QStringLiteral("p_empty"));
    MOUSE_CHECK(model.paper_at(1)->id == QStringLiteral("p_old"));
    MOUSE_CHECK(model.paper_at(2)->id == QStringLiteral("p_new"));
}

void test_paper_details_arxiv_fetching_state(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(420, 560);

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_arxiv");
    d.document_type = QStringLiteral("preprint");
    d.title = QStringLiteral("Spherical Spin Harmonics");
    d.arxiv_id = QStringLiteral("2401.12345v2");
    d.file_name = QStringLiteral("spin.pdf");
    d.file_path = QStringLiteral("~/Articles/spin.pdf");
    details_widget.set_details(d);
    details_widget.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    QToolButton* arxiv_search_btn = nullptr;
    for (QToolButton* btn : details_widget.findChildren<QToolButton*>(QStringLiteral("iconButton"))) {
        if (btn->property("role").toString() == QStringLiteral("arxivSearch")) {
            arxiv_search_btn = btn;
            break;
        }
    }
    MOUSE_CHECK(arxiv_search_btn != nullptr);
    MOUSE_CHECK(arxiv_search_btn->isEnabled());
    MOUSE_CHECK(arxiv_search_btn->toolTip().contains(QStringLiteral("Search arXiv")));
    MOUSE_CHECK(!arxiv_search_btn->icon().isNull());

    QString emitted_id;
    QObject::connect(&details_widget, &mouse::PaperDetailsWidget::arxiv_search_requested,
                     [&](const QString& candidate) { emitted_id = candidate; });
    arxiv_search_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(emitted_id == QStringLiteral("2401.12345v2"));

    details_widget.set_arxiv_fetching(true);
    MOUSE_CHECK(!arxiv_search_btn->isEnabled());
    MOUSE_CHECK(arxiv_search_btn->toolTip().contains(QStringLiteral("Fetching")));
    MOUSE_CHECK(!arxiv_search_btn->icon().isNull());

    details_widget.set_arxiv_fetching(false);
    MOUSE_CHECK(arxiv_search_btn->isEnabled());
    MOUSE_CHECK(arxiv_search_btn->toolTip().contains(QStringLiteral("Search arXiv")));

    // Empty arXiv hides the row in read-only mode and disables search button.
    d.arxiv_id.clear();
    details_widget.set_details(d);
    QCoreApplication::processEvents();
    MOUSE_CHECK(!arxiv_search_btn->isEnabled());
    MOUSE_CHECK(!arxiv_search_btn->isVisible());

    // Unlocking for editing reveals the empty arXiv row again.
    details_widget.set_edit_unlocked(true);
    QCoreApplication::processEvents();
    MOUSE_CHECK(arxiv_search_btn->isVisible());
}

void test_paper_details_similar_button_label(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(420, 560);

    auto find_similar_btn = [&details_widget]() -> QPushButton* {
        for (QPushButton* btn : details_widget.findChildren<QPushButton*>(QStringLiteral("chipButton"))) {
            if (btn->text().startsWith(QStringLiteral("Similar"))) {
                return btn;
            }
        }
        return nullptr;
    };

    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_sim");
    d.title = QStringLiteral("Embedding Check");
    d.has_embedding = true;
    details_widget.set_details(d);
    details_widget.show();
    QCoreApplication::processEvents();

    QPushButton* sim_btn = find_similar_btn();
    MOUSE_CHECK(sim_btn != nullptr);
    MOUSE_CHECK(sim_btn->text() == QStringLiteral("Similar (AI)"));
    MOUSE_CHECK(sim_btn->toolTip().contains(QStringLiteral("AI semantic embeddings")));

    d.has_embedding = false;
    details_widget.set_details(d);
    QCoreApplication::processEvents();

    MOUSE_CHECK(sim_btn->text() == QStringLiteral("Similar (Lexical)"));
    MOUSE_CHECK(sim_btn->toolTip().contains(QStringLiteral("FTS5 BM25")));
}

void test_references_raw_citation_and_details_snippets(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    // Issue 6: raw_citation shown when title/authors/venue are empty even if doi is present.
    mouse::PaperReferencesWidget refs_widget;
    refs_widget.resize(480, 500);
    auto* tree = refs_widget.findChild<QTreeWidget*>();
    MOUSE_CHECK(tree != nullptr);

    mouse::PaperReference ref_with_raw;
    ref_with_raw.doi = QStringLiteral("10.1000/with-raw");
    ref_with_raw.raw_citation = QStringLiteral("<i>Smith, J.</i> (2021) Spin harmonics on S2.");

    mouse::PaperReference ref_bare_doi;
    ref_bare_doi.doi = QStringLiteral("10.1000/bare-only");
    ref_bare_doi.raw_citation = QStringLiteral("doi:10.1000/bare-only");

    refs_widget.set_references({ref_with_raw, ref_bare_doi});
    refs_widget.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    MOUSE_CHECK(tree->topLevelItemCount() == 2);
    const QString text0 = tree->topLevelItem(0)->text(1);
    const QString text1 = tree->topLevelItem(1)->text(1);
    MOUSE_CHECK(text0.contains(QStringLiteral("Smith, J. (2021) Spin harmonics on S2.")));
    MOUSE_CHECK(text0.contains(QStringLiteral("DOI: 10.1000/with-raw")));
    MOUSE_CHECK(text0.indexOf(QStringLiteral("Smith, J.")) <
                text0.indexOf(QStringLiteral("DOI: 10.1000/with-raw")));
    MOUSE_CHECK(text1 == QStringLiteral("DOI: 10.1000/bare-only"));

    QToolButton* resolve_btn = nullptr;
    for (QToolButton* btn : refs_widget.findChildren<QToolButton*>(QStringLiteral("filterChipButton"))) {
        if (btn->text().contains(QStringLiteral("Resolve"))) {
            resolve_btn = btn;
            break;
        }
    }
    MOUSE_CHECK(resolve_btn != nullptr);
    MOUSE_CHECK(resolve_btn->isVisible());
    MOUSE_CHECK(resolve_btn->text() == QStringLiteral("Resolve 2 DOIs"));

    // Issue 5: 7 snippets render immediately under SEARCH MATCHES (7) and emit full TextSnippet.
    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(440, 640);
    mouse::PaperDetails d;
    d.id = QStringLiteral("doc_snip");
    d.title = QStringLiteral("Spin Harmonics");
    details_widget.set_details(d);

    std::vector<mouse::TextSnippet> snips7;
    for (int i = 0; i < 7; ++i) {
        mouse::TextSnippet s;
        s.field = QStringLiteral("fulltext");
        s.html = QStringLiteral("match <b>spin harmonics</b> #%1").arg(i);
        s.search_term = QStringLiteral("spin harmonics");
        s.context_plain = QStringLiteral("context around spin harmonics #%1").arg(i);
        s.occurrence_index = i;
        snips7.push_back(std::move(s));
    }
    details_widget.set_snippets(snips7);
    details_widget.show();
    QCoreApplication::processEvents();

    bool found_heading_7 = false;
    for (QLabel* lbl : details_widget.findChildren<QLabel*>(QStringLiteral("sectionHeading"))) {
        if (lbl->text() == QStringLiteral("SEARCH MATCHES (7)")) {
            found_heading_7 = true;
            break;
        }
    }
    MOUSE_CHECK(found_heading_7);

    const auto snip_labels7 =
        details_widget.findChildren<QLabel*>(QStringLiteral("detailsSnippetLabel"));
    MOUSE_CHECK(snip_labels7.size() == 7);
    MOUSE_CHECK(snip_labels7[3]->text().contains(QStringLiteral("#4 [fulltext]")));

    mouse::TextSnippet clicked_snip;
    bool snip_emitted = false;
    QObject::connect(&details_widget, &mouse::PaperDetailsWidget::snippet_clicked,
                     [&](const mouse::TextSnippet& snip) {
                         snip_emitted = true;
                         clicked_snip = snip;
                     });
    emit snip_labels7[3]->linkActivated(QStringLiteral("mouse-jump-idx:3"));
    QCoreApplication::processEvents();
    MOUSE_CHECK(snip_emitted);
    MOUSE_CHECK(clicked_snip.occurrence_index == 3);
    MOUSE_CHECK(clicked_snip.context_plain == QStringLiteral("context around spin harmonics #3"));

    // > 12 snippets collapses initially to 12 with "Show all N matches" expander.
    std::vector<mouse::TextSnippet> snips15;
    for (int i = 0; i < 15; ++i) {
        mouse::TextSnippet s;
        s.field = QStringLiteral("fulltext");
        s.html = QStringLiteral("item %1").arg(i);
        s.search_term = QStringLiteral("spin");
        s.context_plain = QStringLiteral("ctx %1").arg(i);
        s.occurrence_index = i;
        snips15.push_back(std::move(s));
    }
    details_widget.set_snippets(snips15);
    QCoreApplication::processEvents();

    MOUSE_CHECK(details_widget.findChildren<QLabel*>(QStringLiteral("detailsSnippetLabel")).size() == 12);
    QPushButton* show_all_btn = nullptr;
    for (QPushButton* btn : details_widget.findChildren<QPushButton*>(QStringLiteral("ghostButton"))) {
        if (btn->text() == QStringLiteral("Show all 15 matches")) {
            show_all_btn = btn;
            break;
        }
    }
    MOUSE_CHECK(show_all_btn != nullptr && show_all_btn->isVisible());
    show_all_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(details_widget.findChildren<QLabel*>(QStringLiteral("detailsSnippetLabel")).size() == 15);
}

void test_workspace_tabs_library_pinned_on_overflow(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::WorkspaceTabWidget tabs;
    tabs.resize(520, 400);

    auto* lib_page = new QWidget(&tabs);
    tabs.set_library_page(lib_page, QStringLiteral("Library"));
    tabs.setTabIcon(0, mouse::icon(mouse::IconId::Library, mouse::ThemeManager::instance().tokens().text_secondary, 14));
    tabs.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    QToolButton* library_btn = tabs.library_tab_button();
    QTabBar* pdf_tab_bar = tabs.pdf_tab_bar();
    auto* divider = tabs.findChild<QFrame*>(QStringLiteral("pinnedTabDivider"));
    MOUSE_CHECK(library_btn != nullptr);
    MOUSE_CHECK(pdf_tab_bar != nullptr);
    MOUSE_CHECK(divider != nullptr);
    MOUSE_CHECK(!divider->isVisible());

    const QRect initial_lib_geom = library_btn->geometry();
    MOUSE_CHECK(library_btn->isVisible());
    MOUSE_CHECK(initial_lib_geom.x() == 0);
    MOUSE_CHECK(initial_lib_geom.width() > 0);
    MOUSE_CHECK(library_btn->isChecked());
    MOUSE_CHECK(tabs.currentIndex() == 0);

    std::vector<QWidget*> pdf_pages;
    pdf_pages.reserve(16);
    const QIcon doc_icon =
        mouse::icon(mouse::IconId::FileText, mouse::ThemeManager::instance().tokens().text_secondary, 14);
    for (int i = 0; i < 16; ++i) {
        auto* page = new QWidget(&tabs);
        pdf_pages.push_back(page);
        const int idx = tabs.add_pdf_tab(
            page, doc_icon, QStringLiteral("Long Research Paper Title #%1 On Spherical Harmonics").arg(i));
        MOUSE_CHECK(idx == i + 1);
    }
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    MOUSE_CHECK(tabs.count() == 17);
    MOUSE_CHECK(tabs.currentIndex() == 0);
    MOUSE_CHECK(divider->isVisible());
    MOUSE_CHECK(!pdf_tab_bar->property("pdfActive").toBool());

    tabs.setCurrentIndex(16);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    MOUSE_CHECK(tabs.currentIndex() == 16);
    MOUSE_CHECK(tabs.currentWidget() == pdf_pages.back());
    MOUSE_CHECK(!library_btn->isChecked());
    MOUSE_CHECK(pdf_tab_bar->property("pdfActive").toBool());
    MOUSE_CHECK(library_btn->isVisible());
    MOUSE_CHECK(library_btn->geometry().x() == 0);
    MOUSE_CHECK(library_btn->geometry().width() == initial_lib_geom.width());
    MOUSE_CHECK(pdf_tab_bar->x() >= library_btn->geometry().right());
    MOUSE_CHECK(tabs.width() == 520);

    library_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.currentIndex() == 0);
    MOUSE_CHECK(tabs.currentWidget() == lib_page);
    MOUSE_CHECK(library_btn->isChecked());
    MOUSE_CHECK(!pdf_tab_bar->property("pdfActive").toBool());

    library_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.currentIndex() == 0);
    MOUSE_CHECK(library_btn->isChecked());

    emit pdf_tab_bar->tabBarClicked(15);
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.currentIndex() == 16);
    MOUSE_CHECK(tabs.currentWidget() == pdf_pages.back());
    MOUSE_CHECK(pdf_tab_bar->property("pdfActive").toBool());

    // Remove tab 1 while on Library -> stay on Library.
    library_btn->click();
    QCoreApplication::processEvents();
    QWidget* removed_page_1 = tabs.widget(1);
    tabs.removeTab(1);
    delete removed_page_1;
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.currentIndex() == 0);
    MOUSE_CHECK(tabs.count() == 16);

    // Switch to tab 3, remove tab 1 -> active shifts to 2 pointing to the same page.
    tabs.setCurrentIndex(3);
    QWidget* tracked_page = tabs.currentWidget();
    MOUSE_CHECK(tracked_page != nullptr);
    QWidget* removed_page_2 = tabs.widget(1);
    tabs.removeTab(1);
    delete removed_page_2;
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.currentIndex() == 2);
    MOUSE_CHECK(tabs.currentWidget() == tracked_page);

    // Remove all remaining PDF tabs -> return to Library and hide divider.
    while (tabs.count() > 1) {
        QWidget* page = tabs.widget(tabs.count() - 1);
        tabs.removeTab(tabs.count() - 1);
        delete page;
    }
    QCoreApplication::processEvents();
    MOUSE_CHECK(tabs.count() == 1);
    MOUSE_CHECK(tabs.currentIndex() == 0);
    MOUSE_CHECK(library_btn->isChecked());
    MOUSE_CHECK(!divider->isVisible());

    // Zoomed font keeps Library button unclipped and pinned at x == 0.
    const QFont zoomed = mouse::ThemeManager::instance().ui_font(13.0);
    tabs.apply_ui_font(zoomed);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }
    MOUSE_CHECK(library_btn->geometry().x() == 0);
    MOUSE_CHECK(library_btn->width() >= library_btn->minimumWidth());
}

void test_workspace_tabs_stationary_close_button(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    const QIcon doc_icon =
        mouse::icon(mouse::IconId::FileText, mouse::ThemeManager::instance().tokens().text_secondary, 14);
    auto attach_close_btn = [](mouse::WorkspaceTabWidget& tabs, int idx) -> QToolButton* {
        auto* btn = new QToolButton(tabs.pdf_tab_bar());
        btn->setObjectName(QStringLiteral("tabCloseButton"));
        btn->setFixedSize(24, 24);
        tabs.setTabButton(idx, QTabBar::RightSide, btn);
        return btn;
    };

    // Case A: Mixed short/long titles, non-overflow, active tab closed repeatedly.
    {
        mouse::WorkspaceTabWidget tabs;
        tabs.resize(1100, 400);
        auto* lib_page = new QWidget(&tabs);
        tabs.set_library_page(lib_page, QStringLiteral("Library"));

        const QStringList titles{
            QStringLiteral("Hi"),
            QStringLiteral("Polynomial Curvelets on Higher-Dimensional Spheres and Adaptive Frames"),
            QStringLiteral("X"),
            QStringLiteral("Another Very Long Paper Title About Seismic Imaging"),
        };
        std::vector<QToolButton*> close_btns;
        for (const QString& title : titles) {
            auto* page = new QWidget(&tabs);
            const int idx = tabs.add_pdf_tab(page, doc_icon, title);
            close_btns.push_back(attach_close_btn(tabs, idx));
        }

        tabs.setCurrentIndex(1);
        tabs.show();
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }

        QTabBar* pdf_tab_bar = tabs.pdf_tab_bar();
        const QSize expected_tab_size = pdf_tab_bar->tabRect(0).size();
        for (int i = 1; i < pdf_tab_bar->count(); ++i) {
            MOUSE_CHECK(pdf_tab_bar->tabRect(i).size() == expected_tab_size);
        }

        const QRect expected_close_geom = close_btns[0]->geometry();
        const QPoint expected_in_tabs = close_btns[0]->mapTo(&tabs, QPoint(0, 0));

        for (int step = 1; step <= 3; ++step) {
            QWidget* page = tabs.widget(1);
            tabs.removeTab(1);
            delete page;
            for (int i = 0; i < 4; ++i) {
                QCoreApplication::processEvents();
            }
            MOUSE_CHECK(tabs.currentIndex() == 1);
            MOUSE_CHECK(close_btns[step]->geometry() == expected_close_geom);
            MOUSE_CHECK(close_btns[step]->mapTo(&tabs, QPoint(0, 0)) == expected_in_tabs);
        }
    }

    // Case B: Closing inactive tabs while Library is active.
    {
        mouse::WorkspaceTabWidget tabs;
        tabs.resize(1100, 400);
        auto* lib_page = new QWidget(&tabs);
        tabs.set_library_page(lib_page, QStringLiteral("Library"));

        const QStringList titles{
            QStringLiteral("Short"),
            QStringLiteral("Very Long Title Spanning Many Characters In The Tab Strip"),
            QStringLiteral("Z"),
        };
        std::vector<QToolButton*> close_btns;
        for (const QString& title : titles) {
            auto* page = new QWidget(&tabs);
            const int idx = tabs.add_pdf_tab(page, doc_icon, title);
            close_btns.push_back(attach_close_btn(tabs, idx));
        }

        tabs.show();
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }
        MOUSE_CHECK(tabs.currentIndex() == 0);

        const QRect expected_close_geom = close_btns[0]->geometry();
        QWidget* page = tabs.widget(1);
        tabs.removeTab(1);
        delete page;
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }
        MOUSE_CHECK(tabs.currentIndex() == 0);
        MOUSE_CHECK(close_btns[1]->geometry() == expected_close_geom);
    }

    // Case C: Overflowed / scrolled tab bar (left side and rightmost end).
    {
        mouse::WorkspaceTabWidget tabs;
        tabs.resize(520, 400);
        auto* lib_page = new QWidget(&tabs);
        tabs.set_library_page(lib_page, QStringLiteral("Library"));

        std::vector<QToolButton*> close_btns;
        for (int i = 0; i < 12; ++i) {
            auto* page = new QWidget(&tabs);
            const QString title = (i % 2 == 0)
                                      ? QStringLiteral("T%1").arg(i)
                                      : QStringLiteral("Long Research Paper Title #%1 On Wavelets").arg(i);
            const int idx = tabs.add_pdf_tab(page, doc_icon, title);
            close_btns.push_back(attach_close_btn(tabs, idx));
        }

        tabs.setCurrentIndex(1);
        tabs.show();
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }

        const QRect expected_left_geom = close_btns[0]->geometry();
        QWidget* first_page = tabs.widget(1);
        tabs.removeTab(1);
        delete first_page;
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }
        MOUSE_CHECK(close_btns[1]->geometry() == expected_left_geom);

        // Scroll to the rightmost tab and close it; previous tab should slide into the same spot.
        const int last_idx = tabs.count() - 1;
        tabs.setCurrentIndex(last_idx);
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }

        QToolButton* last_btn = close_btns.back();
        QToolButton* prev_btn = close_btns[close_btns.size() - 2];
        const QRect expected_right_geom = last_btn->geometry();
        QWidget* last_page = tabs.widget(last_idx);
        tabs.removeTab(last_idx);
        delete last_page;
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }
        MOUSE_CHECK(prev_btn->geometry() == expected_right_geom);
    }

    // Case D: Dynamic shrinking as tabs fill the bar, locked width during rapid close,
    // and expansion once the pointer leaves the tab bar.
    {
        mouse::WorkspaceTabWidget tabs;
        tabs.resize(900, 400);
        auto* lib_page = new QWidget(&tabs);
        tabs.set_library_page(lib_page, QStringLiteral("Library"));

        std::vector<QToolButton*> close_btns;
        for (int i = 0; i < 6; ++i) {
            auto* page = new QWidget(&tabs);
            const int idx =
                tabs.add_pdf_tab(page, doc_icon, QStringLiteral("Research Paper #%1").arg(i));
            close_btns.push_back(attach_close_btn(tabs, idx));
        }

        tabs.setCurrentIndex(1);
        tabs.show();
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }

        QTabBar* pdf_tab_bar = tabs.pdf_tab_bar();
        const int shrunk_w = pdf_tab_bar->tabRect(0).width();
        MOUSE_CHECK(shrunk_w > 0);
        MOUSE_CHECK(shrunk_w * pdf_tab_bar->count() <= pdf_tab_bar->width());

        const QRect expected_close_geom = close_btns[0]->geometry();
        for (int step = 1; step <= 3; ++step) {
            QWidget* page = tabs.widget(1);
            tabs.removeTab(1);
            delete page;
            for (int i = 0; i < 4; ++i) {
                QCoreApplication::processEvents();
            }
            MOUSE_CHECK(pdf_tab_bar->tabRect(0).width() == shrunk_w);
            MOUSE_CHECK(close_btns[step]->geometry() == expected_close_geom);
        }

        // Pointer leaves the tab bar -> remaining tabs expand to reclaim space.
        QEvent leave_ev(QEvent::Leave);
        QCoreApplication::sendEvent(pdf_tab_bar, &leave_ev);
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
        }
        MOUSE_CHECK(pdf_tab_bar->tabRect(0).width() > shrunk_w);
    }
}

void test_search_chip_bar_and_completer(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"),
                                          mouse::ThemeMode::Light);

    mouse::SearchChipBar bar;
    MOUSE_CHECK(!bar.isVisible());

    const auto parsed = mouse::parse_search_query("author:Wapenaar -venue:SEG year:bad");
    bar.set_state(parsed.chips, parsed.warnings);
    bar.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }
    MOUSE_CHECK(bar.isVisible());

    const auto chip_frames = bar.findChildren<QFrame*>(QStringLiteral("filterChip"));
    MOUSE_CHECK(chip_frames.size() == 3);
    MOUSE_CHECK(chip_frames[0]->property("negated").toBool() == false);
    MOUSE_CHECK(chip_frames[1]->property("negated").toBool() == true);

    auto* clear_btn = bar.findChild<QToolButton*>(QStringLiteral("clearChipsButton"));
    MOUSE_CHECK(clear_btn != nullptr);

    auto* warn_lbl = bar.findChild<QLabel*>(QStringLiteral("filterWarningChip"));
    MOUSE_CHECK(warn_lbl != nullptr);
    MOUSE_CHECK(warn_lbl->text().contains(QStringLiteral("Invalid year")));

    std::optional<std::pair<std::size_t, std::size_t>> removed_span;
    QObject::connect(&bar, &mouse::SearchChipBar::remove_chip_requested,
                     [&](std::size_t s, std::size_t e) { removed_span = std::pair{s, e}; });

    const auto close_btns = bar.findChildren<QToolButton*>(QStringLiteral("filterChipClose"));
    MOUSE_CHECK(close_btns.size() == 3);
    close_btns[0]->click();
    MOUSE_CHECK(removed_span.has_value());
    MOUSE_CHECK(removed_span->first == parsed.chips[0].span_start);
    MOUSE_CHECK(removed_span->second == parsed.chips[0].span_end);

    bool cleared_all = false;
    QObject::connect(&bar, &mouse::SearchChipBar::clear_all_chips_requested,
                     [&]() { cleared_all = true; });
    clear_btn->click();
    MOUSE_CHECK(cleared_all);

    // Suggestion builder tests
    mouse::SearchFacets facets;
    facets.authors = {{QStringLiteral("A. B. Swapper"), 10},
                      {QStringLiteral("Kees Wapenaar"), 5},
                      {QStringLiteral("Wei Chan"), 4}};
    facets.venues = {{QStringLiteral("Geophysical Journal International"), 5},
                     {QStringLiteral("Geophysics"), 12}};
    facets.max_year = 2025;

    // Word-start ranking: `author:wap` ranks "Kees Wapenaar" ahead of "A. B. Swapper"
    const auto auth_ctx = mouse::analyze_completion_context("author:wap", 10, false);
    const auto auth_sugs = mouse::build_search_suggestions(auth_ctx, facets);
    MOUSE_CHECK(auth_sugs.size() == 2);
    MOUSE_CHECK(auth_sugs[0].label == QStringLiteral("Kees Wapenaar"));
    MOUSE_CHECK(auth_sugs[1].label == QStringLiteral("A. B. Swapper"));

    const auto venue_ctx = mouse::analyze_completion_context("venue:geo", 9, false);
    const auto venue_sugs = mouse::build_search_suggestions(venue_ctx, facets);
    MOUSE_CHECK(venue_sugs.size() == 2);
    MOUSE_CHECK(venue_sugs[0].label == QStringLiteral("Geophysical Journal International"));

    const auto has_ctx = mouse::analyze_completion_context("has:", 4, false);
    const auto has_sugs = mouse::build_search_suggestions(has_ctx, facets);
    MOUSE_CHECK(has_sugs.size() == 9);

    const auto is_ctx = mouse::analyze_completion_context("is:", 3, false);
    const auto is_sugs = mouse::build_search_suggestions(is_ctx, facets);
    MOUSE_CHECK(is_sugs.size() == 4);

    const auto key_ctx = mouse::analyze_completion_context("", 0, true);
    const auto key_sugs = mouse::build_search_suggestions(key_ctx, facets);
    MOUSE_CHECK(key_sugs.size() == 16);

    // Child overlay positioning, passive mode, and active keyboard navigation
    QWidget container;
    container.resize(600, 400);
    QLineEdit anchor(&container);
    anchor.setGeometry(12, 10, 320, 32);
    container.show();

    mouse::SearchCompleterPopup popup(&container);
    std::optional<mouse::SearchCompleterPopup::Suggestion> chosen;
    QObject::connect(&popup, &mouse::SearchCompleterPopup::suggestion_chosen,
                     [&](const mouse::SearchCompleterPopup::Suggestion& s) { chosen = s; });

    // Passive mode: Enter returns false (submits search), Tab accepts row 0, Down+Enter accepts row 0
    popup.show_suggestions(&anchor, venue_sugs, true);
    QCoreApplication::processEvents();
    MOUSE_CHECK(popup.isVisible());
    MOUSE_CHECK(popup.current_row() == -1);
    MOUSE_CHECK(popup.y() >= anchor.y() + anchor.height());
    MOUSE_CHECK(container.rect().contains(popup.geometry()));

    QKeyEvent passive_enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    MOUSE_CHECK(!popup.handle_key_event(&passive_enter));
    MOUSE_CHECK(!popup.isVisible());
    MOUSE_CHECK(!chosen.has_value());

    popup.show_suggestions(&anchor, venue_sugs, true);
    QKeyEvent tab_ev(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    MOUSE_CHECK(popup.handle_key_event(&tab_ev));
    MOUSE_CHECK(chosen.has_value());
    MOUSE_CHECK(chosen->label == QStringLiteral("Geophysical Journal International"));
    chosen.reset();

    popup.show_suggestions(&anchor, venue_sugs, true);
    QKeyEvent down_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    MOUSE_CHECK(popup.handle_key_event(&down_ev));
    MOUSE_CHECK(popup.current_row() == 0);
    QKeyEvent enter_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    MOUSE_CHECK(popup.handle_key_event(&enter_ev));
    MOUSE_CHECK(chosen.has_value());
    MOUSE_CHECK(chosen->label == QStringLiteral("Geophysical Journal International"));
    chosen.reset();

    // Never pre-selects row 0 so Enter submits typed text as-is; Down selects row 0, Esc hides
    popup.show_suggestions(&anchor, venue_sugs, false);
    QCoreApplication::processEvents();
    MOUSE_CHECK(popup.isVisible());
    MOUSE_CHECK(popup.suggestion_count() == 2);
    MOUSE_CHECK(popup.current_row() == -1);
    MOUSE_CHECK(!popup.handle_key_event(&enter_ev));
    MOUSE_CHECK(!chosen.has_value());
    MOUSE_CHECK(!popup.isVisible());

    popup.show_suggestions(&anchor, venue_sugs, false);
    MOUSE_CHECK(popup.handle_key_event(&down_ev));
    MOUSE_CHECK(popup.current_row() == 0);
    MOUSE_CHECK(popup.handle_key_event(&down_ev));
    MOUSE_CHECK(popup.current_row() == 1);
    MOUSE_CHECK(popup.handle_key_event(&enter_ev));
    MOUSE_CHECK(chosen.has_value());
    MOUSE_CHECK(chosen->label == QStringLiteral("Geophysics"));
    MOUSE_CHECK(!popup.isVisible());

    popup.show_suggestions(&anchor, venue_sugs, false);
    QKeyEvent esc_ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    MOUSE_CHECK(popup.handle_key_event(&esc_ev));
    MOUSE_CHECK(!popup.isVisible());
}

void test_search_filter_popover(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_dark"),
                                          mouse::ThemeMode::Dark);

    QWidget container;
    container.resize(1000, 700);
    QToolButton anchor(&container);
    anchor.setGeometry(780, 10, 80, 32);
    anchor.setText(QStringLiteral("Filter"));
    container.show();

    mouse::SearchFacets facets;
    facets.authors = {{QStringLiteral("Kees Wapenaar"), 46}, {QStringLiteral("Wei Chan"), 12}};
    facets.venues = {{QStringLiteral("Geophysics"), 120}, {QStringLiteral("GJI"), 40}};
    facets.types = {{QStringLiteral("article"), 1500}, {QStringLiteral("preprint"), 200}};
    facets.keywords = {{QStringLiteral("marchenko"), 25}};
    facets.tags = {{QStringLiteral("fwi"), 18}};
    facets.max_year = 2025;

    mouse::SearchFilterPopover popover(&container);
    popover.set_facets(facets);
    const QFont zoomed = mouse::ThemeManager::instance().ui_font(13.0);
    popover.apply_font(zoomed);

    std::optional<QString> applied_query;
    bool closed_fired = false;
    QObject::connect(&popover, &mouse::SearchFilterPopover::apply_requested,
                     [&](const QString& q) { applied_query = q; });
    QObject::connect(&popover, &mouse::SearchFilterPopover::closed,
                     [&]() { closed_fired = true; });

    const std::string initial_q =
        "seismic author:\"Kees Wapenaar\" year:2015..2024 has:tex is:unresolved -elastic";
    popover.open_for_query(&anchor, initial_q);
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    MOUSE_CHECK(popover.isVisible());
    MOUSE_CHECK(container.rect().contains(popover.geometry()));

    auto* scroll = popover.findChild<QScrollArea*>();
    auto* body = popover.findChild<QWidget*>(QStringLiteral("filterPopoverBody"));
    MOUSE_CHECK(scroll != nullptr && body != nullptr);
    MOUSE_CHECK(!scroll->verticalScrollBar()->isVisible());
    MOUSE_CHECK(body->sizeHint().width() <= scroll->viewport()->width());

    const QFontMetrics fm(zoomed);
    const int min_year_w = fm.horizontalAdvance(QStringLiteral("From")) + 32;
    for (const QComboBox* cb : popover.findChildren<QComboBox*>(QStringLiteral("filterCombo"))) {
        const QPoint br = cb->mapTo(scroll->viewport(), cb->rect().bottomRight());
        MOUSE_CHECK(br.x() <= scroll->viewport()->width());
    }
    for (const QToolButton* pill :
         popover.findChildren<QToolButton*>(QStringLiteral("filterTogglePill"))) {
        const QPoint br = pill->mapTo(scroll->viewport(), pill->rect().bottomRight());
        MOUSE_CHECK(br.x() <= scroll->viewport()->width());
        MOUSE_CHECK(pill->width() >= pill->sizeHint().width());
    }

    // Check pre-populated fields & pills
    const auto combos = popover.findChildren<QComboBox*>(QStringLiteral("filterCombo"));
    MOUSE_CHECK(combos.size() == 7);
    MOUSE_CHECK(combos[0]->currentText() == QStringLiteral("Kees Wapenaar"));

    const auto edits = popover.findChildren<QLineEdit*>();
    bool found_year_from = false;
    bool found_year_to = false;
    bool found_exclude = false;
    for (const QLineEdit* e : edits) {
        const QPoint br = e->mapTo(&popover, e->rect().bottomRight());
        MOUSE_CHECK(br.x() <= popover.width());
        if (e->placeholderText() == QStringLiteral("From") &&
            e->text() == QStringLiteral("2015")) {
            found_year_from = true;
            MOUSE_CHECK(e->width() >= min_year_w);
        } else if (e->placeholderText() == QStringLiteral("To") &&
                   e->text() == QStringLiteral("2024")) {
            found_year_to = true;
            MOUSE_CHECK(e->width() >= min_year_w);
        } else if (e->placeholderText().contains(QStringLiteral("elastic")) &&
                   e->text() == QStringLiteral("elastic")) {
            found_exclude = true;
        }
    }
    MOUSE_CHECK(found_year_from);
    MOUSE_CHECK(found_year_to);
    MOUSE_CHECK(found_exclude);

    const auto pills = popover.findChildren<QToolButton*>(QStringLiteral("filterTogglePill"));
    MOUSE_CHECK(pills.size() == 14);
    QToolButton* pdf_pill = nullptr;
    QToolButton* tex_pill = nullptr;
    QToolButton* unres_pill = nullptr;
    for (QToolButton* b : pills) {
        if (b->text() == QStringLiteral("PDF")) {
            pdf_pill = b;
        } else if (b->text() == QStringLiteral("TeX")) {
            tex_pill = b;
        } else if (b->text() == QStringLiteral("Unresolved")) {
            unres_pill = b;
        }
    }
    MOUSE_CHECK(pdf_pill != nullptr && !pdf_pill->isChecked());
    MOUSE_CHECK(tex_pill != nullptr && tex_pill->isChecked());
    MOUSE_CHECK(unres_pill != nullptr && unres_pill->isChecked());

    // Edit Venue, click PDF (-> has:pdf), clear To year -> >=2015, then click Apply Filters
    combos[1]->setCurrentText(QStringLiteral("Geophysics"));
    pdf_pill->click();
    for (QLineEdit* e : edits) {
        if (e->placeholderText() == QStringLiteral("To")) {
            e->clear();
        }
    }
    QToolButton* preset_2020 = nullptr;
    for (QToolButton* b : popover.findChildren<QToolButton*>(QStringLiteral("filterPresetBtn"))) {
        if (b->text() == QStringLiteral("2020+")) {
            preset_2020 = b;
        }
    }
    MOUSE_CHECK(preset_2020 != nullptr);
    preset_2020->click();

    auto* apply_btn = popover.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    MOUSE_CHECK(apply_btn != nullptr);
    apply_btn->click();

    MOUSE_CHECK(closed_fired);
    MOUSE_CHECK(!popover.isVisible());
    MOUSE_CHECK(applied_query.has_value());
    const std::string out_utf8 = applied_query->toUtf8().toStdString();
    MOUSE_CHECK(out_utf8.find("seismic") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("author:\"Kees Wapenaar\"") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("venue:Geophysics") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("year:>=2020") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("is:unresolved") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("has:pdf") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("has:tex") != std::string::npos);
    MOUSE_CHECK(out_utf8.find("-elastic") != std::string::npos);
}

void test_ai_snippets_rendering_and_jump(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::PaperDetailsWidget details_widget;
    details_widget.resize(460, 620);
    mouse::PaperDetails d;
    d.id = QStringLiteral("waz_paper");
    d.title = QStringLiteral("Amplitude-preserving 3D reverse time migration");
    details_widget.set_details(d);

    const std::vector<mouse::AiChunkMatch> chunks{
        {0, 0.91,
         QStringLiteral("Title: Test\nAuthors: Y. Zhang\n\n"
                        "We derive true amplitude diffraction-stack weights for 3D WAZ RTM imaging.")},
    };
    const auto snips = mouse::Database::build_ai_chunk_snippets(
        chunks, {"diffraction-stack", "WAZ", "RTM"},
        QStringLiteral("Derives 3D WAZ RTM diffraction-stack amplitude weights."));
    MOUSE_CHECK(snips.size() == 2);

    details_widget.set_snippets(snips);
    details_widget.show();
    QCoreApplication::processEvents();

    const auto labels =
        details_widget.findChildren<QLabel*>(QStringLiteral("detailsSnippetLabel"));
    MOUSE_CHECK(labels.size() == 2);
    MOUSE_CHECK(labels[0]->text().contains(QStringLiteral("[AI Summary]")));
    MOUSE_CHECK(labels[1]->text().contains(QStringLiteral("[AI Passage (91%)]")));

    mouse::TextSnippet jumped;
    bool jumped_emitted = false;
    QObject::connect(&details_widget, &mouse::PaperDetailsWidget::snippet_clicked,
                     [&](const mouse::TextSnippet& snip) {
                         jumped_emitted = true;
                         jumped = snip;
                     });
    emit labels[1]->linkActivated(QStringLiteral("mouse-jump-idx:1"));
    QCoreApplication::processEvents();
    MOUSE_CHECK(jumped_emitted);
    MOUSE_CHECK(jumped.search_term.compare(QStringLiteral("diffraction-stack"), Qt::CaseInsensitive) == 0);
    MOUSE_CHECK(jumped.context_plain.contains(QStringLiteral("WAZ RTM")));
}

void test_workspace_tabs_movable_reorder(QApplication& /*app*/) {
    mouse::WorkspaceTabWidget tabs;
    tabs.resize(900, 400);

    auto* lib_page = new QWidget(&tabs);
    auto* map_page = new QWidget(&tabs);
    tabs.set_library_page(lib_page, QStringLiteral("Library"));
    tabs.set_map_page(map_page, QStringLiteral("Map"));

    auto* page_a = new QWidget(&tabs);
    auto* page_b = new QWidget(&tabs);
    auto* page_c = new QWidget(&tabs);
    tabs.add_pdf_tab(page_a, QIcon(), QStringLiteral("Paper A"));
    tabs.add_pdf_tab(page_b, QIcon(), QStringLiteral("Paper B"));
    tabs.add_pdf_tab(page_c, QIcon(), QStringLiteral("Paper C"));

    QTabBar* pdf_bar = tabs.pdf_tab_bar();
    MOUSE_CHECK(pdf_bar != nullptr);
    MOUSE_CHECK(pdf_bar->isMovable());

    int last_from = -1;
    int last_to = -1;
    QObject::connect(&tabs, &mouse::WorkspaceTabWidget::tabMoved, &tabs,
                     [&](int from, int to) {
                         last_from = from;
                         last_to = to;
                     });

    // Move while pinned Map tab is active: pinned tab stays active, pages reorder.
    tabs.setCurrentIndex(1);
    pdf_bar->moveTab(0, 2);  // [A, B, C] -> [B, C, A]
    MOUSE_CHECK(last_from == 2 && last_to == 4);
    MOUSE_CHECK(tabs.currentIndex() == 1);
    MOUSE_CHECK(tabs.currentWidget() == map_page);
    MOUSE_CHECK(tabs.widget(2) == page_b);
    MOUSE_CHECK(tabs.widget(3) == page_c);
    MOUSE_CHECK(tabs.widget(4) == page_a);
    MOUSE_CHECK(tabs.indexOf(page_a) == 4);

    // Move the active tab forward.
    tabs.setCurrentIndex(2);  // page_b
    pdf_bar->moveTab(0, 1);   // [B, C, A] -> [C, B, A]
    MOUSE_CHECK(last_from == 2 && last_to == 3);
    MOUSE_CHECK(tabs.currentIndex() == 3);
    MOUSE_CHECK(tabs.currentWidget() == page_b);
    MOUSE_CHECK(tabs.widget(2) == page_c);
    MOUSE_CHECK(tabs.widget(3) == page_b);
    MOUSE_CHECK(tabs.widget(4) == page_a);

    // Move another tab backwards across the active tab.
    pdf_bar->moveTab(2, 0);  // [C, B, A] -> [A, C, B]
    MOUSE_CHECK(last_from == 4 && last_to == 2);
    MOUSE_CHECK(tabs.currentIndex() == 4);
    MOUSE_CHECK(tabs.currentWidget() == page_b);
    MOUSE_CHECK(tabs.widget(2) == page_a);
    MOUSE_CHECK(tabs.widget(3) == page_c);
    MOUSE_CHECK(tabs.widget(4) == page_b);

    // Move another tab forward across the active tab.
    tabs.setCurrentIndex(3);  // page_c
    pdf_bar->moveTab(0, 2);   // [A, C, B] -> [C, B, A]
    MOUSE_CHECK(last_from == 2 && last_to == 4);
    MOUSE_CHECK(tabs.currentIndex() == 2);
    MOUSE_CHECK(tabs.currentWidget() == page_c);
    MOUSE_CHECK(tabs.widget(2) == page_c);
    MOUSE_CHECK(tabs.widget(3) == page_b);
    MOUSE_CHECK(tabs.widget(4) == page_a);
}

void test_workspace_tabs_with_pinned_map(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);
    mouse::WorkspaceTabWidget tabs;
    auto* lib_page = new QWidget(&tabs);
    auto* map_page = new QWidget(&tabs);
    tabs.set_library_page(lib_page, QStringLiteral("Library"));
    tabs.set_map_page(map_page, QStringLiteral("Map"));

    MOUSE_CHECK(tabs.pdf_tab_offset() == 2);
    MOUSE_CHECK(tabs.is_pinned_index(0));
    MOUSE_CHECK(tabs.is_pinned_index(1));
    MOUSE_CHECK(!tabs.is_pinned_index(2));
    MOUSE_CHECK(tabs.count() == 2);

    const QIcon doc_ic = mouse::icon(mouse::IconId::FileText, QColor(180, 180, 180), 14);
    auto* pdf_page = new QWidget(&tabs);
    const int pdf_idx = tabs.add_pdf_tab(pdf_page, doc_ic, QStringLiteral("Paper A"));
    MOUSE_CHECK(pdf_idx == 2);

    tabs.setCurrentIndex(1);
    MOUSE_CHECK(tabs.currentIndex() == 1);
    MOUSE_CHECK(tabs.currentWidget() == map_page);

    // Pinned Map tab cannot be removed via removeTab
    tabs.removeTab(1);
    MOUSE_CHECK(tabs.count() == 3);
    MOUSE_CHECK(tabs.currentIndex() == 1);

    // PDF tab can be removed
    tabs.removeTab(2);
    MOUSE_CHECK(tabs.count() == 2);
    MOUSE_CHECK(tabs.currentIndex() == 1);
}

void test_topic_map_widget_smoke(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);

    mouse::TopicMapTab tab(std::filesystem::path("/nonexistent/mouse.db"));
    tab.resize(1000, 650);
    tab.show();

    std::vector<mouse::TopicMapInputDoc> inputs;
    for (int i = 0; i < 6; ++i) {
        mouse::TopicMapInputDoc d;
        d.id = QStringLiteral("g0_%1").arg(i);
        d.title = QStringLiteral("Seismic Imaging %1").arg(i);
        d.authors_display = QStringLiteral("Author A");
        d.year = 2023;
        d.x = -200.0 + i * 20.0;
        d.y = -100.0 + i * 15.0;
        d.has_projection = true;
        d.chunk_embeddings.push_back({1.0f, 0.0f, 0.05f * static_cast<float>(i), 0.0f});
        inputs.push_back(std::move(d));
    }
    for (int i = 0; i < 6; ++i) {
        mouse::TopicMapInputDoc d;
        d.id = QStringLiteral("g1_%1").arg(i);
        d.title = QStringLiteral("Neural Operators %1").arg(i);
        d.authors_display = QStringLiteral("Author B");
        d.year = 2024;
        d.x = 200.0 + i * 20.0;
        d.y = 100.0 + i * 15.0;
        d.has_projection = true;
        d.chunk_embeddings.push_back({0.0f, 1.0f, 0.0f, 0.05f * static_cast<float>(i)});
        inputs.push_back(std::move(d));
    }
    {
        mouse::TopicMapInputDoc bridge;
        bridge.id = QStringLiteral("bridge_1");
        bridge.title = QStringLiteral("Neural Seismic Operator");
        bridge.authors_display = QStringLiteral("Author C");
        bridge.year = 2025;
        bridge.x = 0.0;
        bridge.y = 0.0;
        bridge.has_projection = true;
        bridge.chunk_embeddings.push_back({1.0f, 0.0f, 0.0f, 0.0f});
        bridge.chunk_embeddings.push_back({0.0f, 1.0f, 0.0f, 0.0f});
        inputs.push_back(std::move(bridge));
    }

    tab.set_data_for_test(std::move(inputs));
    app.processEvents();

    MOUSE_CHECK(tab.groups_list()->count() >= 3);
    MOUSE_CHECK(tab.papers_list()->count() == 13);

    const QPixmap rendered = tab.canvas()->grab();
    MOUSE_CHECK(!rendered.isNull());

    const QPointF bridge_screen = tab.canvas()->world_to_screen_for_test(0.0, 0.0);
    const int hit = tab.canvas()->hit_test_point_for_test(bridge_screen);
    MOUSE_CHECK(hit >= 0);

    QString activated_id;
    QObject::connect(&tab, &mouse::TopicMapTab::paper_open_requested, &tab,
                     [&](const QString& doc_id) { activated_id = doc_id; });

    QMouseEvent dbl(QEvent::MouseButtonDblClick, bridge_screen, bridge_screen, Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tab.canvas(), &dbl);
    app.processEvents();
    MOUSE_CHECK(!activated_id.isEmpty());
}

void test_link_label_settings() {
    const QString openrouter = QStringLiteral("openrouter");
    const QString gemini = QStringLiteral("gemini");
    QStringList keys{openrouter};
    const auto has_key = [&keys](const QString& provider) { return keys.contains(provider); };

    mouse::LinkLabelSettings none({}, has_key);
    MOUSE_CHECK(!none.choice().complete());

    const mouse::LinkLabelChoice saved{openrouter, QStringLiteral("maker/some-model")};
    mouse::LinkLabelSettings settings(saved, has_key);
    MOUSE_CHECK(settings.choice() == saved);
    auto* provider = settings.findChild<QComboBox*>(QStringLiteral("linkLabelProvider"));
    auto* model = settings.findChild<QComboBox*>(QStringLiteral("linkLabelModel"));
    auto* note = settings.findChild<QLabel*>(QStringLiteral("linkLabelKeyNote"));
    MOUSE_CHECK(provider != nullptr && model != nullptr && note != nullptr);

    // Only a provider with a key can be chosen.
    const auto* items = qobject_cast<QStandardItemModel*>(provider->model());
    const int gemini_row = provider->findData(gemini);
    MOUSE_CHECK(items->item(provider->findData(openrouter))->isEnabled());
    MOUSE_CHECK(!items->item(gemini_row)->isEnabled());
    MOUSE_CHECK(provider->itemText(gemini_row) == QStringLiteral("Gemini (needs an API key)"));
    MOUSE_CHECK(note->text().contains(QStringLiteral("Gemini")) && !note->isHidden());
    keys << gemini;
    settings.refresh_keys();
    MOUSE_CHECK(items->item(gemini_row)->isEnabled() && note->isHidden());

    // Switching providers inherits the new provider's default model from API Keys,
    // while remembering the override for the previous provider.
    const auto cfg = mouse::load_library_config();
    provider->setCurrentIndex(gemini_row);
    MOUSE_CHECK(settings.choice() == (mouse::LinkLabelChoice{gemini, cfg.llm_model_gemini}));
    MOUSE_CHECK(model->count() > 0);
    provider->setCurrentIndex(provider->findData(openrouter));
    MOUSE_CHECK(settings.choice() == saved);
    provider->setCurrentIndex(0);
    MOUSE_CHECK(settings.choice() == mouse::LinkLabelChoice{});
}

/// The turns are shared with the mouse command, which keeps the last request's time in a file.
void test_shared_rate_limit(QApplication& app) {
    using std::chrono::milliseconds;
    const QTemporaryDir dir;
    const QByteArray before = qgetenv("MOUSE_RATE_LIMIT_DIR");
    qputenv("MOUSE_RATE_LIMIT_DIR", dir.path().toUtf8());
    const QString provider = QStringLiteral("test");
    const auto stamp = [&]() {
        QFile file(dir.filePath(QStringLiteral("test.lock")));
        return file.open(QIODevice::ReadOnly) ? file.readAll().toLongLong() : 0;
    };

    mouse::wait_for_shared_rate_limit(provider, milliseconds(150));
    const qint64 first = stamp();
    MOUSE_CHECK(first > 0);
    mouse::wait_for_shared_rate_limit(provider, milliseconds(150));
    MOUSE_CHECK(stamp() - first >= 150);

    // The request goes out after the wait, and not at all once its sender is gone.
    int sent = 0;
    auto gone = std::make_unique<QObject>();
    mouse::after_shared_rate_limit(provider, milliseconds(1), gone.get(), [&]() { sent += 100; });
    gone.reset();
    mouse::after_shared_rate_limit(provider, milliseconds(1), &app, [&]() { ++sent; });
    MOUSE_CHECK(sent == 0);
    const QDeadlineTimer deadline(5000);
    while (sent == 0 && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    MOUSE_CHECK(sent == 1);
    qputenv("MOUSE_RATE_LIMIT_DIR", before);
}

void test_api_keys_dialog(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);

    mouse::ApiKeysDialog dlg(nullptr, false);
    const QFont zoomed = mouse::ThemeManager::instance().ui_font(13.0);
    dlg.setFont(zoomed);
    for (QWidget* w : dlg.findChildren<QWidget*>()) {
        w->setFont(zoomed);
    }
    dlg.show();
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
    }

    auto* key_edit = dlg.findChild<QLineEdit*>(QStringLiteral("apiKeyInput"));
    auto* vis_btn = dlg.findChild<QToolButton*>(QStringLiteral("apiKeyVisibilityBtn"));
    auto* or_edit = dlg.findChild<QLineEdit*>(QStringLiteral("openrouterKeyInput"));
    auto* or_vis_btn = dlg.findChild<QToolButton*>(QStringLiteral("openrouterKeyVisibilityBtn"));
    auto* oa_edit = dlg.findChild<QLineEdit*>(QStringLiteral("openalexKeyInput"));
    auto* oa_vis_btn = dlg.findChild<QToolButton*>(QStringLiteral("openalexKeyVisibilityBtn"));
    auto* s2_edit = dlg.findChild<QLineEdit*>(QStringLiteral("s2KeyInput"));
    auto* s2_vis_btn = dlg.findChild<QToolButton*>(QStringLiteral("s2KeyVisibilityBtn"));
    auto* test_btn = dlg.findChild<QPushButton*>(QStringLiteral("testKeyButton"));
    auto* clear_btn = dlg.findChild<QPushButton*>(QStringLiteral("clearKeyButton"));
    auto* save_btn = dlg.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    auto* cancel_btn = dlg.findChild<QPushButton*>(QStringLiteral("ghostButton"));

    MOUSE_CHECK(key_edit != nullptr);
    MOUSE_CHECK(vis_btn != nullptr);
    MOUSE_CHECK(or_edit != nullptr);
    MOUSE_CHECK(or_vis_btn != nullptr);
    MOUSE_CHECK(oa_edit != nullptr);
    MOUSE_CHECK(oa_vis_btn != nullptr);
    MOUSE_CHECK(s2_edit != nullptr);
    MOUSE_CHECK(s2_vis_btn != nullptr);
    MOUSE_CHECK(test_btn != nullptr);
    MOUSE_CHECK(clear_btn != nullptr);
    MOUSE_CHECK(save_btn != nullptr);
    MOUSE_CHECK(cancel_btn != nullptr);

    for (auto [edit, btn] : std::array<std::pair<QLineEdit*, QToolButton*>, 4>{
             {{key_edit, vis_btn},
              {or_edit, or_vis_btn},
              {oa_edit, oa_vis_btn},
              {s2_edit, s2_vis_btn}}}) {
        MOUSE_CHECK(edit->echoMode() == QLineEdit::Password);
        MOUSE_CHECK(btn->text() == QStringLiteral("Show"));
        btn->click();
        QCoreApplication::processEvents();
        MOUSE_CHECK(edit->echoMode() == QLineEdit::Normal);
        MOUSE_CHECK(btn->text() == QStringLiteral("Hide"));
        btn->click();
        QCoreApplication::processEvents();
        MOUSE_CHECK(edit->echoMode() == QLineEdit::Password);
    }

    // Ensure zoomed layout accommodates controls without zero/negative geometry.
    auto* tab_widget = dlg.findChild<QTabWidget*>(QStringLiteral("apiKeysTabs"));
    auto* gemini_list = dlg.findChild<QListWidget*>(QStringLiteral("geminiKeysList"));
    auto* or_list = dlg.findChild<QListWidget*>(QStringLiteral("openrouterKeysList"));
    auto* oa_list = dlg.findChild<QListWidget*>(QStringLiteral("openalexKeysList"));
    auto* s2_list = dlg.findChild<QListWidget*>(QStringLiteral("s2KeysList"));
    auto* mathpix_id_input = dlg.findChild<QLineEdit*>(QStringLiteral("mathpixAppIdInput"));
    auto* mathpix_key_input = dlg.findChild<QLineEdit*>(QStringLiteral("mathpixAppKeyInput"));
    auto* add_btn = dlg.findChild<QPushButton*>(QStringLiteral("geminiAddKeyBtn"));
    auto* active_btn = dlg.findChild<QPushButton*>(QStringLiteral("geminiSetActiveBtn"));
    auto* remove_btn = dlg.findChild<QPushButton*>(QStringLiteral("geminiRemoveKeyBtn"));
    MOUSE_CHECK(tab_widget != nullptr && tab_widget->count() == 5);
    MOUSE_CHECK(gemini_list != nullptr && or_list != nullptr && oa_list != nullptr &&
                s2_list != nullptr && mathpix_id_input != nullptr && mathpix_key_input != nullptr);
    MOUSE_CHECK(add_btn != nullptr && active_btn != nullptr && remove_btn != nullptr);
    MOUSE_CHECK(test_btn->text() == QStringLiteral("Test Gemini Key"));
    tab_widget->setCurrentIndex(1);
    QCoreApplication::processEvents();
    MOUSE_CHECK(test_btn->text() == QStringLiteral("Test OpenRouter Key"));
    tab_widget->setCurrentIndex(0);
    QCoreApplication::processEvents();
    MOUSE_CHECK(test_btn->text() == QStringLiteral("Test Gemini Key"));
    // Verify Mathpix Test button enables only when both App ID and App Key have text.
    auto* mathpix_id_edit = dlg.findChild<QLineEdit*>(QStringLiteral("mathpixAppIdInput"));
    auto* mathpix_key_edit = dlg.findChild<QLineEdit*>(QStringLiteral("mathpixAppKeyInput"));
    MOUSE_CHECK(mathpix_id_edit != nullptr && mathpix_key_edit != nullptr);
    tab_widget->setCurrentIndex(4);
    QCoreApplication::processEvents();
    MOUSE_CHECK(test_btn->text() == QStringLiteral("Test Mathpix Credentials"));
    mathpix_id_edit->setText(QStringLiteral("test-id"));
    QCoreApplication::processEvents();
    mathpix_key_edit->setText(QStringLiteral("test-key"));
    QCoreApplication::processEvents();
    MOUSE_CHECK(test_btn->isEnabled());
    tab_widget->setCurrentIndex(0);
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.width() >= 520);
    MOUSE_CHECK(save_btn->isVisible() && save_btn->width() >= save_btn->sizeHint().width());
    MOUSE_CHECK(cancel_btn->isVisible() && cancel_btn->width() >= cancel_btn->sizeHint().width());

    // Verify all five service tabs display their clickable API key URL.
    const std::array<QString, 5> expected_urls{
        QStringLiteral("https://aistudio.google.com/api-keys"),
        QStringLiteral("https://openrouter.ai/keys"),
        QStringLiteral("https://openalex.org/settings/api"),
        QStringLiteral("https://www.semanticscholar.org/product/api"),
        QStringLiteral("https://console.mathpix.com/"),
    };
    for (int i = 0; i < 5; ++i) {
        QWidget* page = tab_widget->widget(i);
        MOUSE_CHECK(page != nullptr);
        bool found_url = false;
        for (QLabel* lbl : page->findChildren<QLabel*>()) {
            if (lbl->openExternalLinks() &&
                lbl->text().contains(expected_urls[static_cast<std::size_t>(i)])) {
                found_url = true;
                break;
            }
        }
        MOUSE_CHECK(found_url);
    }
}

void test_onboarding_dialog(QApplication& app) {
    mouse::ThemeManager::instance().apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);

    QTemporaryDir tmp;
    MOUSE_CHECK(tmp.isValid());
    const std::filesystem::path cfg_path =
        std::filesystem::path(tmp.path().toStdString()) / ".mouse" / "config.json";
    const QString lib_path = tmp.path() + QStringLiteral("/MyLibrary");
    const QString inbox_path = tmp.path() + QStringLiteral("/MyLibrary/Inbox");

    mouse::OnboardingDialog dlg(nullptr, cfg_path, false);
    dlg.show();
    QCoreApplication::processEvents();

    auto* lib_edit = dlg.findChild<QLineEdit*>(QStringLiteral("onboardingLibraryDirInput"));
    auto* inbox_edit = dlg.findChild<QLineEdit*>(QStringLiteral("onboardingInboxDirInput"));
    auto* link_label = dlg.findChild<QLabel*>(QStringLiteral("onboardingProviderLinkLabel"));
    auto* opt_label = dlg.findChild<QLabel*>(QStringLiteral("onboardingOptionalKeysLabel"));
    auto* gemini_edit = dlg.findChild<QLineEdit*>(QStringLiteral("onboardingGeminiKeyInput"));
    auto* gemini_vis = dlg.findChild<QToolButton*>(QStringLiteral("onboardingGeminiKeyVisibilityBtn"));
    auto* openrouter_edit =
        dlg.findChild<QLineEdit*>(QStringLiteral("onboardingOpenRouterKeyInput"));
    auto* openrouter_vis =
        dlg.findChild<QToolButton*>(QStringLiteral("onboardingOpenRouterKeyVisibilityBtn"));
    auto* skip_btn = dlg.findChild<QPushButton*>(QStringLiteral("onboardingSkipBtn"));
    auto* back_btn = dlg.findChild<QPushButton*>(QStringLiteral("onboardingBackBtn"));
    auto* next_btn = dlg.findChild<QPushButton*>(QStringLiteral("onboardingNextBtn"));
    auto* start_btn = dlg.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    auto* cap0 = dlg.findChild<QLabel*>(QStringLiteral("onboardingShowcaseCaption0"));
    auto* cap1 = dlg.findChild<QLabel*>(QStringLiteral("onboardingShowcaseCaption1"));
    auto* cap2 = dlg.findChild<QLabel*>(QStringLiteral("onboardingShowcaseCaption2"));
    auto* cap3 = dlg.findChild<QLabel*>(QStringLiteral("onboardingShowcaseCaption3"));
    auto* summary = dlg.findChild<QLabel*>(QStringLiteral("onboardingReadySummary"));

    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::LibraryTourStep);
    MOUSE_CHECK(lib_edit != nullptr && inbox_edit != nullptr);
    MOUSE_CHECK(link_label != nullptr && opt_label != nullptr);
    MOUSE_CHECK(gemini_edit != nullptr && gemini_vis != nullptr);
    MOUSE_CHECK(openrouter_edit != nullptr && openrouter_vis != nullptr);
    MOUSE_CHECK(skip_btn != nullptr && back_btn != nullptr && next_btn != nullptr &&
                start_btn != nullptr);
    MOUSE_CHECK(cap0 != nullptr && cap1 != nullptr && cap2 != nullptr && cap3 != nullptr &&
                summary != nullptr);
    MOUSE_CHECK(cap0->text().contains(QStringLiteral("Instant full-text search")));
    MOUSE_CHECK(!back_btn->isVisible());

    // Steps 1 -> 2 -> 3 -> 4: Linear tour pages
    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::ReaderTourStep);
    MOUSE_CHECK(cap1->text().contains(QStringLiteral("multi-tab reading")));
    MOUSE_CHECK(back_btn->isVisible());

    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::MapTourStep);
    MOUSE_CHECK(cap2->text().contains(QStringLiteral("Semantic embeddings")));

    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::FamilyTourStep);
    MOUSE_CHECK(cap3->text().contains(QStringLiteral("ancestors and descendants")));

    // Step 5: Folders
    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::FoldersStep);
    lib_edit->setText(lib_path);
    inbox_edit->setText(inbox_path);

    // Step 6: Optional API Keys
    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::KeysStep);
    auto* emb_note = dlg.findChild<QLabel*>(QStringLiteral("onboardingEmbeddingsNote"));
    auto* sec_note = dlg.findChild<QLabel*>(QStringLiteral("onboardingKeySecurityNote"));
    MOUSE_CHECK(emb_note != nullptr);
    MOUSE_CHECK(emb_note->text().contains(QStringLiteral("Map empty?")));
    MOUSE_CHECK(emb_note->text().contains(QStringLiteral("Gemini")));
    MOUSE_CHECK(sec_note != nullptr && !sec_note->text().contains(QStringLiteral(".env")));
    MOUSE_CHECK(link_label->openExternalLinks());
    MOUSE_CHECK(link_label->text().contains(QStringLiteral("https://aistudio.google.com/api-keys")));
    MOUSE_CHECK(link_label->text().contains(QStringLiteral("https://openrouter.ai/keys")));
    MOUSE_CHECK(opt_label->text().contains(QStringLiteral("https://openalex.org/settings/api")));
    MOUSE_CHECK(
        opt_label->text().contains(QStringLiteral("https://www.semanticscholar.org/product/api")));
    MOUSE_CHECK(opt_label->text().contains(QStringLiteral("https://console.mathpix.com/")));
    auto* keys_pill = dlg.findChild<QPushButton*>(QStringLiteral("onboardingStepPill5"));
    MOUSE_CHECK(keys_pill != nullptr && keys_pill->text() == QStringLiteral("API Keys"));

    MOUSE_CHECK(gemini_edit->echoMode() == QLineEdit::Password);
    gemini_vis->setChecked(true);
    MOUSE_CHECK(gemini_edit->echoMode() == QLineEdit::Normal);
    MOUSE_CHECK(openrouter_edit->echoMode() == QLineEdit::Password);
    openrouter_vis->setChecked(true);
    MOUSE_CHECK(openrouter_edit->echoMode() == QLineEdit::Normal);

    // Step 7: Ready & Finish
    next_btn->click();
    QCoreApplication::processEvents();
    MOUSE_CHECK(dlg.current_step() == mouse::OnboardingDialog::ReadyStep);
    MOUSE_CHECK(summary->text().contains(lib_path));
    start_btn->click();
    QCoreApplication::processEvents();

    MOUSE_CHECK(dlg.result() == QDialog::Accepted);
    MOUSE_CHECK(std::filesystem::exists(cfg_path));
    MOUSE_CHECK(QDir(lib_path).exists());
    MOUSE_CHECK(QDir(inbox_path).exists());
}

void test_author_edit_roundtrip_multiword_surname(QApplication& /*app*/) {
    bool has_et_al = false;
    const QString braced_input = QStringLiteral(
        "Carlos Alberto {da Costa Filho}, Sergio Barragan, Benjamin Huard");
    const auto parsed_braced =
        mouse::PaperDetailsWidget::parse_authors_text(braced_input, has_et_al);
    MOUSE_CHECK(!has_et_al);
    MOUSE_CHECK(parsed_braced.size() == 3);
    MOUSE_CHECK(parsed_braced[0].first_name == QStringLiteral("Carlos Alberto"));
    MOUSE_CHECK(parsed_braced[0].last_name == QStringLiteral("da Costa Filho"));
    MOUSE_CHECK(parsed_braced[1].first_name == QStringLiteral("Sergio"));
    MOUSE_CHECK(parsed_braced[1].last_name == QStringLiteral("Barragan"));
    MOUSE_CHECK(parsed_braced[2].first_name == QStringLiteral("Benjamin"));
    MOUSE_CHECK(parsed_braced[2].last_name == QStringLiteral("Huard"));

    // Formatting for edit preserves the multi-word surname boundary and round-trips cleanly.
    mouse::PaperDetails d;
    d.authors = parsed_braced;
    const QString formatted = mouse::PaperDetailsWidget::format_authors_for_edit(d);
    MOUSE_CHECK(formatted == braced_input);

    const auto reparsed = mouse::PaperDetailsWidget::parse_authors_text(formatted, has_et_al);
    MOUSE_CHECK(reparsed.size() == 3);
    MOUSE_CHECK(reparsed[0].first_name == QStringLiteral("Carlos Alberto"));
    MOUSE_CHECK(reparsed[0].last_name == QStringLiteral("da Costa Filho"));

    // Semicolon + Last, First format also continues to work and preserves on round-trip.
    const QString semi_input =
        QStringLiteral("da Costa Filho, Carlos Alberto; Sergio Barragan");
    const auto parsed_semi = mouse::PaperDetailsWidget::parse_authors_text(semi_input, has_et_al);
    MOUSE_CHECK(parsed_semi.size() == 2);
    MOUSE_CHECK(parsed_semi[0].first_name == QStringLiteral("Carlos Alberto"));
    MOUSE_CHECK(parsed_semi[0].last_name == QStringLiteral("da Costa Filho"));
    MOUSE_CHECK(parsed_semi[1].first_name == QStringLiteral("Sergio"));
    MOUSE_CHECK(parsed_semi[1].last_name == QStringLiteral("Barragan"));

    mouse::PaperDetails single;
    single.authors = {mouse::AuthorName{QStringLiteral("Carlos Alberto"),
                                        QStringLiteral("da Costa Filho")}};
    const QString single_formatted = mouse::PaperDetailsWidget::format_authors_for_edit(single);
    MOUSE_CHECK(single_formatted == QStringLiteral("Carlos Alberto {da Costa Filho}"));
    const auto single_reparsed =
        mouse::PaperDetailsWidget::parse_authors_text(single_formatted, has_et_al);
    MOUSE_CHECK(single_reparsed.size() == 1);
    MOUSE_CHECK(single_reparsed[0].first_name == QStringLiteral("Carlos Alberto"));
    MOUSE_CHECK(single_reparsed[0].last_name == QStringLiteral("da Costa Filho"));
}

void test_extract_year_historical_and_modern() {
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral("984")) == 984);
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral(" 984 ")) == 984);
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral("984-01-01")) == 984);
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral("1450")) == 1450);
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral("2024-05-15")) == 2024);
    MOUSE_CHECK(mouse::PaperDetailsWidget::extract_year(QStringLiteral("May 1998")) == 1998);
    MOUSE_CHECK(!mouse::PaperDetailsWidget::extract_year(QStringLiteral("0")).has_value());
    MOUSE_CHECK(!mouse::PaperDetailsWidget::extract_year(QStringLiteral("9999")).has_value());
    MOUSE_CHECK(!mouse::PaperDetailsWidget::extract_year(QStringLiteral("")).has_value());
}

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    mouse::init_theme_system(app);

    test_paper_details_family_tree_button(app);
    test_paper_details_no_clipping_at_zoom_3(app);
    test_table_delegate_preserves_zoomed_font(app);
    test_paper_details_live_resize_reflow(app);
    test_paper_references_lazy_hidden_build(app);
    test_paper_details_doi_fetching_state(app);
    test_paper_details_global_edit_lock(app);
    test_author_edit_roundtrip_multiword_surname(app);
    test_table_model_no_tooltips(app);
    test_paper_details_arxiv_fetching_state(app);
    test_paper_details_similar_button_label(app);
    test_references_raw_citation_and_details_snippets(app);
    test_workspace_tabs_library_pinned_on_overflow(app);
    test_workspace_tabs_stationary_close_button(app);
    test_search_chip_bar_and_completer(app);
    test_search_filter_popover(app);
    test_ai_snippets_rendering_and_jump(app);
    test_workspace_tabs_with_pinned_map(app);
    test_workspace_tabs_movable_reorder(app);
    test_extract_year_historical_and_modern();
    test_topic_map_widget_smoke(app);
    test_shared_rate_limit(app);
    test_link_label_settings();
    test_api_keys_dialog(app);
    test_onboarding_dialog(app);

    std::cout << "All mouse_qt_ui_tests passed.\n";
    return 0;
}
