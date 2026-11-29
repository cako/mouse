#include "paper_details_widget.hpp"
#include "paper_references_widget.hpp"
#include "paper_table_model.hpp"
#include "theme.hpp"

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
    MOUSE_CHECK(icon_btns.size() == 4);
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

    std::cout << "All mouse_qt_ui_tests passed.\n";
    return 0;
}
