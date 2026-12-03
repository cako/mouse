#include "icons.hpp"
#include "paper_details_widget.hpp"
#include "paper_references_widget.hpp"
#include "paper_table_model.hpp"
#include "theme.hpp"
#include "workspace_tab_widget.hpp"

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTabBar>
#include <QToolButton>
#include <QTreeWidget>
#include <cstdlib>
#include <iostream>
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
    MOUSE_CHECK(icon_btns.size() == 5);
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
                    mouse::PaperTableModel::ColVenue}) {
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
    MOUSE_CHECK(abs_edit != nullptr && abs_edit->isVisible());
    MOUSE_CHECK(save_btn != nullptr && save_btn->isVisible());

    combo->setCurrentText(QStringLiteral("journal_article"));
    abs_edit->setPlainText(QStringLiteral("Edited abstract body."));

    for (QLineEdit* ed : details_widget.findChildren<QLineEdit*>()) {
        if (!ed->isVisible()) {
            continue;
        }
        const QString ph = ed->placeholderText();
        if (ph == QStringLiteral("Paper title")) {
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

    // Empty arXiv shows "(none)" read-only placeholder and disables search button.
    d.arxiv_id.clear();
    details_widget.set_details(d);
    QCoreApplication::processEvents();
    MOUSE_CHECK(!arxiv_search_btn->isEnabled());
    bool found_none_arxiv = false;
    for (QLabel* lbl : details_widget.findChildren<QLabel*>(QStringLiteral("detailsValueLabel"))) {
        if (lbl->isVisible() && lbl->text() == QStringLiteral("(none)") &&
            lbl->toolTip().contains(QStringLiteral("No arXiv ID"))) {
            found_none_arxiv = true;
            break;
        }
    }
    MOUSE_CHECK(found_none_arxiv);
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
        btn->setFixedSize(20, 20);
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
}

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    mouse::init_theme_system(app);

    test_paper_details_no_clipping_at_zoom_3(app);
    test_table_delegate_preserves_zoomed_font(app);
    test_paper_details_live_resize_reflow(app);
    test_paper_references_lazy_hidden_build(app);
    test_paper_details_doi_fetching_state(app);
    test_paper_details_global_edit_lock(app);
    test_table_model_no_tooltips(app);
    test_paper_details_arxiv_fetching_state(app);
    test_paper_details_similar_button_label(app);
    test_references_raw_citation_and_details_snippets(app);
    test_workspace_tabs_library_pinned_on_overflow(app);
    test_workspace_tabs_stationary_close_button(app);

    std::cout << "All mouse_qt_ui_tests passed.\n";
    return 0;
}
