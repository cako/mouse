#include "paper_details_widget.hpp"
#include "crossref.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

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
    lbl->setWordWrap(true);
    lbl->setTextInteractionFlags((clickable_links || external_links)
                                     ? Qt::TextBrowserInteraction
                                     : Qt::TextSelectableByMouse);
    lbl->setOpenExternalLinks(external_links);
    return lbl;
}

[[nodiscard]] QIcon make_lock_icon(bool unlocked, const QColor& stroke) {
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(stroke, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    // Padlock shackle
    if (unlocked) {
        p.drawArc(QRectF(4.8, 2.0, 6.4, 6.2), 15 * 16, 165 * 16);
        p.drawLine(QPointF(4.8, 5.2), QPointF(4.8, 7.2));
    } else {
        p.drawArc(QRectF(4.8, 2.2, 6.4, 6.2), 0, 180 * 16);
        p.drawLine(QPointF(4.8, 5.2), QPointF(4.8, 7.2));
        p.drawLine(QPointF(11.2, 5.2), QPointF(11.2, 7.2));
    }

    // Padlock body
    p.drawRoundedRect(QRectF(3.5, 7.2, 9.0, 6.6), 1.4, 1.4);
    p.setPen(Qt::NoPen);
    p.setBrush(stroke);
    p.drawEllipse(QPointF(8.0, 10.5), 1.0, 1.0);
    return QIcon(pm);
}

[[nodiscard]] QIcon make_search_icon(const QColor& stroke) {
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(stroke, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(6.8, 6.8), 4.1, 4.1);
    p.drawLine(QPointF(9.9, 9.9), QPointF(13.6, 13.6));
    return QIcon(pm);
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
        links.append(QStringLiteral("<a href=\"mouse-author:%1\">%2</a>")
                         .arg(encoded, display.toHtmlEscaped()));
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
        links.append(QStringLiteral("<a href=\"mouse-keyword:%1\">%2</a>")
                         .arg(encoded, clean.toHtmlEscaped()));
    }
    return links.join(QStringLiteral(", "));
}

}  // namespace

PaperDetailsWidget::PaperDetailsWidget(QWidget* parent) : QScrollArea(parent) {
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    content_widget_ = new QWidget(this);
    content_widget_->setObjectName(QStringLiteral("detailsScrollContent"));
    auto* root = new QVBoxLayout(content_widget_);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    empty_label_ = new QLabel(QStringLiteral("Select a paper to view details."), content_widget_);
    empty_label_->setObjectName(QStringLiteral("detailsEmptyLabel"));
    empty_label_->setAlignment(Qt::AlignCenter);
    root->addWidget(empty_label_);

    details_body_ = new QWidget(content_widget_);
    details_body_->setObjectName(QStringLiteral("detailsBody"));
    auto* body = new QVBoxLayout(details_body_);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(8);

    auto* header_row = new QHBoxLayout();
    header_row->setContentsMargins(0, 0, 0, 0);
    header_row->setSpacing(8);

    type_label_ = new QLabel(details_body_);
    type_label_->setObjectName(QStringLiteral("docTypeLabel"));

    status_badge_label_ = new QLabel(details_body_);
    status_badge_label_->setObjectName(QStringLiteral("detailsPendingBadge"));
    status_badge_label_->hide();

    header_row->addWidget(type_label_);
    header_row->addWidget(status_badge_label_);
    header_row->addStretch(1);
    body->addLayout(header_row);

    title_label_ = make_value_label(details_body_);
    title_label_->setObjectName(QStringLiteral("detailsTitleLabel"));
    body->addWidget(title_label_);

    form_layout_ = new QFormLayout();
    form_layout_->setContentsMargins(0, 2, 0, 2);
    form_layout_->setHorizontalSpacing(10);
    form_layout_->setVerticalSpacing(5);
    form_layout_->setLabelAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    authors_val_ = make_value_label(details_body_, true, false);
    venue_val_ = make_value_label(details_body_);
    date_val_ = make_value_label(details_body_);
    publisher_val_ = make_value_label(details_body_);

    doi_row_widget_ = new QWidget(details_body_);
    auto* doi_row_layout = new QHBoxLayout(doi_row_widget_);
    doi_row_layout->setContentsMargins(0, 0, 0, 0);
    doi_row_layout->setSpacing(4);

    doi_val_ = make_value_label(doi_row_widget_, true, true);
    doi_val_->setObjectName(QStringLiteral("detailsValueLabel"));

    doi_edit_ = new QLineEdit(doi_row_widget_);
    doi_edit_->setPlaceholderText(QStringLiteral("10.xxxx/..."));
    doi_edit_->hide();

    doi_lock_btn_ = new QToolButton(doi_row_widget_);
    doi_lock_btn_->setObjectName(QStringLiteral("detailsIconButton"));
    doi_lock_btn_->setCheckable(true);
    doi_lock_btn_->setFocusPolicy(Qt::NoFocus);
    doi_lock_btn_->setAutoRaise(false);
    doi_lock_btn_->setIconSize(QSize(14, 14));
    doi_lock_btn_->setFixedSize(24, 24);
    doi_lock_btn_->setToolTip(QStringLiteral("Unlock DOI to edit"));

    doi_search_btn_ = new QToolButton(doi_row_widget_);
    doi_search_btn_->setObjectName(QStringLiteral("detailsIconButton"));
    doi_search_btn_->setFocusPolicy(Qt::NoFocus);
    doi_search_btn_->setAutoRaise(false);
    doi_search_btn_->setIconSize(QSize(14, 14));
    doi_search_btn_->setFixedSize(24, 24);
    doi_search_btn_->setToolTip(
        QStringLiteral("Search CrossRef with this DOI & preview metadata update"));

    doi_row_layout->addWidget(doi_val_, 1);
    doi_row_layout->addWidget(doi_edit_, 1);
    doi_row_layout->addWidget(doi_lock_btn_);
    doi_row_layout->addWidget(doi_search_btn_);

    arxiv_val_ = make_value_label(details_body_, true, true);
    keywords_val_ = make_value_label(details_body_, true, false);
    file_val_ = make_value_label(details_body_);

    authors_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    venue_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    date_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    publisher_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    arxiv_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    keywords_val_->setObjectName(QStringLiteral("detailsValueLabel"));
    file_val_->setObjectName(QStringLiteral("detailsValueLabel"));

    add_meta_row(QStringLiteral("Authors:"), authors_val_);
    add_meta_row(QStringLiteral("Venue:"), venue_val_);
    add_meta_row(QStringLiteral("Year:"), date_val_);
    add_meta_row(QStringLiteral("Publisher:"), publisher_val_);
    add_meta_row(QStringLiteral("DOI:"), doi_row_widget_);
    add_meta_row(QStringLiteral("arXiv:"), arxiv_val_);
    add_meta_row(QStringLiteral("Keywords:"), keywords_val_);
    add_meta_row(QStringLiteral("File:"), file_val_);
    body->addLayout(form_layout_);
    refresh_doi_icons();

    auto* actions_row = new QHBoxLayout();
    actions_row->setContentsMargins(0, 2, 0, 2);
    actions_row->setSpacing(6);

    open_btn_ = new QPushButton(QStringLiteral("Open PDF"), details_body_);
    reveal_btn_ = new QPushButton(QStringLiteral("Reveal Folder"), details_body_);
    copy_path_btn_ = new QPushButton(QStringLiteral("Copy Path"), details_body_);
    cite_btn_ = new QPushButton(QStringLiteral("Copy Cite"), details_body_);

    for (QPushButton* b : {open_btn_, reveal_btn_, copy_path_btn_, cite_btn_}) {
        b->setObjectName(QStringLiteral("detailsActionButton"));
        b->setFocusPolicy(Qt::NoFocus);
    }

    auto* cite_menu = new QMenu(cite_btn_);
    QAction* bib_act = cite_menu->addAction(QStringLiteral("Copy BibTeX (Ctrl+Shift+C)"));
    QAction* apa_act = cite_menu->addAction(QStringLiteral("Copy APA"));
    QAction* ieee_act = cite_menu->addAction(QStringLiteral("Copy IEEE"));
    cite_btn_->setMenu(cite_menu);
    cite_btn_->setToolTip(QStringLiteral("Copy formatted citation (BibTeX, APA, IEEE)"));

    connect(bib_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::BibTeX); });
    connect(apa_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::Apa); });
    connect(ieee_act, &QAction::triggered, this,
            [this]() { emit copy_citation_requested(CitationFormat::Ieee); });

    actions_row->addWidget(open_btn_);
    actions_row->addWidget(reveal_btn_);
    actions_row->addWidget(copy_path_btn_);
    actions_row->addWidget(cite_btn_);
    actions_row->addStretch(1);
    body->addLayout(actions_row);

    auto* relations_row = new QHBoxLayout();
    relations_row->setContentsMargins(0, 0, 0, 2);
    relations_row->setSpacing(6);

    similar_btn_ = new QPushButton(QStringLiteral("Similar"), details_body_);
    references_btn_ = new QPushButton(QStringLiteral("References (0)"), details_body_);
    cited_by_btn_ = new QPushButton(QStringLiteral("Cited By (0)"), details_body_);
    coupling_btn_ = new QPushButton(QStringLiteral("Shared Refs"), details_body_);

    for (QPushButton* b : {similar_btn_, references_btn_, cited_by_btn_, coupling_btn_}) {
        b->setObjectName(QStringLiteral("detailsActionButton"));
        b->setFocusPolicy(Qt::NoFocus);
    }

    similar_btn_->setToolTip(QStringLiteral("Rank all library papers by similarity"));
    references_btn_->setToolTip(QStringLiteral("Papers in your library cited by this paper"));
    cited_by_btn_->setToolTip(QStringLiteral("Papers in your library that cite this paper"));
    coupling_btn_->setToolTip(
        QStringLiteral("Find library papers sharing overlapping references (bibliographic coupling)"));

    relations_row->addWidget(similar_btn_);
    relations_row->addWidget(references_btn_);
    relations_row->addWidget(cited_by_btn_);
    relations_row->addWidget(coupling_btn_);
    relations_row->addStretch(1);
    body->addLayout(relations_row);

    snippets_heading_ = new QLabel(QStringLiteral("Search Matches"), details_body_);
    snippets_heading_->setObjectName(QStringLiteral("detailsAbstractHeading"));
    snippets_box_ = new QWidget(details_body_);
    snippets_layout_ = new QVBoxLayout(snippets_box_);
    snippets_layout_->setContentsMargins(0, 0, 0, 0);
    snippets_layout_->setSpacing(4);
    snippets_heading_->hide();
    snippets_box_->hide();
    body->addWidget(snippets_heading_);
    body->addWidget(snippets_box_);

    abstract_heading_ = new QLabel(QStringLiteral("Abstract"), details_body_);
    abstract_heading_->setObjectName(QStringLiteral("detailsAbstractHeading"));
    abstract_val_ = make_value_label(details_body_);
    abstract_val_->setObjectName(QStringLiteral("detailsAbstractText"));
    body->addWidget(abstract_heading_);
    body->addWidget(abstract_val_);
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

    connect(open_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::open_pdf_requested);
    connect(doi_lock_btn_, &QToolButton::toggled, this,
            [this](bool checked) { set_doi_unlocked(checked); });
    connect(doi_edit_, &QLineEdit::textChanged, this, [this](const QString&) {
        update_doi_controls();
    });
    auto trigger_doi_search = [this]() {
        const QString raw = doi_lock_btn_->isChecked() ? doi_edit_->text() : saved_doi_;
        const QString norm = normalize_doi(raw);
        if (!is_valid_doi(norm)) {
            emit status_message(QStringLiteral("Enter a valid DOI (10.xxxx/...) to search CrossRef"));
            return;
        }
        emit crossref_search_requested(norm);
    };
    connect(doi_search_btn_, &QToolButton::clicked, this, trigger_doi_search);
    connect(doi_edit_, &QLineEdit::returnPressed, this, trigger_doi_search);
    connect(similar_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_similar_requested);
    connect(references_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::find_references_requested);
    connect(cited_by_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_cited_by_requested);
    connect(coupling_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::find_coupling_requested);
    connect(reveal_btn_, &QPushButton::clicked, this, [this]() {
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
    connect(copy_path_btn_, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(expand_home_path(current_file_path_));
        emit status_message(QStringLiteral("Copied file path"));
    });

    clear();
}

void PaperDetailsWidget::set_details(const PaperDetails& details) {
    empty_label_->hide();
    details_body_->show();

    current_details_ = details;
    current_file_path_ = details.file_path;
    type_label_->setText(format_doc_type(details.document_type));
    if (details.enrichment_status == EnrichmentStatus::Unresolved) {
        status_badge_label_->setObjectName(QStringLiteral("detailsUnresolvedBadge"));
        status_badge_label_->setText(QStringLiteral("⚠ Unresolved"));
        status_badge_label_->setToolTip(QStringLiteral(
            "Online/LLM enrichment was attempted but could not resolve metadata.\n"
            "Verify title, authors, year, and venue."));
        status_badge_label_->style()->unpolish(status_badge_label_);
        status_badge_label_->style()->polish(status_badge_label_);
        status_badge_label_->show();
    } else if (details.enrichment_status == EnrichmentStatus::Pending) {
        status_badge_label_->setObjectName(QStringLiteral("detailsPendingBadge"));
        status_badge_label_->setText(QStringLiteral("○ Unenriched"));
        status_badge_label_->setToolTip(QStringLiteral(
            "Metadata extracted locally; online/LLM enrichment has not completed yet."));
        status_badge_label_->style()->unpolish(status_badge_label_);
        status_badge_label_->style()->polish(status_badge_label_);
        status_badge_label_->show();
    } else {
        status_badge_label_->hide();
    }
    title_label_->setText(details.title.isEmpty() ? QStringLiteral("(Untitled)") : details.title);

    set_rich_form_row(authors_val_, build_clickable_authors_html(details),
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
    set_form_row(venue_val_, venue_display);

    QString date_display = details.publication_date.trimmed();
    if (date_display.isEmpty() && details.year) {
        date_display = QString::number(*details.year);
    }
    set_form_row(date_val_, date_display);
    set_form_row(publisher_val_, details.publisher.trimmed());

    saved_doi_ = normalize_doi(details.doi);
    set_doi_unlocked(false);

    const QString arxiv_clean = details.arxiv_id.trimmed();
    if (arxiv_clean.isEmpty()) {
        set_link_row(arxiv_val_, {}, {});
    } else {
        set_link_row(arxiv_val_, QStringLiteral("arXiv:%1").arg(arxiv_clean),
                     QStringLiteral("https://arxiv.org/abs/") + arxiv_clean);
    }

    set_rich_form_row(keywords_val_, build_clickable_keywords_html(details),
                      QStringLiteral("Click a keyword to filter library"));

    QString file_display = details.file_name.trimmed();
    const QString resolved = expand_home_path(details.file_path);
    if (file_display.isEmpty() && !resolved.isEmpty()) {
        file_display = QFileInfo(resolved).fileName();
    }
    const QString size_str = format_file_size(details.file_size_bytes);
    if (!file_display.isEmpty() && !size_str.isEmpty()) {
        file_display.append(QStringLiteral(" (%1)").arg(size_str));
    }
    set_form_row(file_val_, file_display, resolved);

    const bool has_file = !resolved.isEmpty();
    open_btn_->setEnabled(has_file);
    reveal_btn_->setEnabled(has_file);
    copy_path_btn_->setEnabled(has_file);
    cite_btn_->setEnabled(true);

    similar_btn_->setEnabled(true);
    references_btn_->setText(
        QStringLiteral("References (%1)").arg(details.in_library_references_count));
    references_btn_->setEnabled(details.in_library_references_count > 0);
    cited_by_btn_->setText(
        QStringLiteral("Cited By (%1)").arg(details.in_library_cited_by_count));
    cited_by_btn_->setEnabled(details.in_library_cited_by_count > 0);
    coupling_btn_->setEnabled(details.total_references_count > 0 ||
                              details.in_library_references_count > 0);

    const QString abs_clean = details.abstract_text.trimmed();
    const bool has_abs = !abs_clean.isEmpty();
    abstract_heading_->setVisible(has_abs);
    abstract_val_->setVisible(has_abs);
    abstract_val_->setText(abs_clean);

    verticalScrollBar()->setValue(0);
}

void PaperDetailsWidget::set_snippets(const std::vector<TextSnippet>& snippets) {
    clear_snippets();
    if (snippets.empty()) {
        return;
    }

    for (const TextSnippet& snip : snippets) {
        auto* lbl = new QLabel(snippets_box_);
        lbl->setObjectName(QStringLiteral("detailsSnippetLabel"));
        lbl->setWordWrap(true);
        lbl->setTextFormat(Qt::RichText);
        lbl->setTextInteractionFlags(Qt::TextBrowserInteraction);
        lbl->setOpenExternalLinks(false);
        if (current_font_.pointSizeF() > 0.0) {
            lbl->setFont(current_font_);
        }

        const QString term_encoded =
            QString::fromLatin1(QUrl::toPercentEncoding(snip.search_term));
        lbl->setText(
            QStringLiteral("<b>[%1]</b> %2 &nbsp;<a href=\"mouse-jump:%3\">Jump to PDF &rarr;</a>")
                .arg(snip.field.toHtmlEscaped(), snip.html, term_encoded));
        lbl->setToolTip(QStringLiteral("Open PDF and jump to '%1'").arg(snip.search_term));

        connect(lbl, &QLabel::linkActivated, this, [this](const QString& link) {
            static constexpr QStringView kPrefix = u"mouse-jump:";
            if (link.startsWith(kPrefix)) {
                const QString term = QUrl::fromPercentEncoding(link.mid(kPrefix.size()).toUtf8());
                if (!term.isEmpty()) {
                    emit snippet_clicked(term);
                }
            }
        });
        snippets_layout_->addWidget(lbl);
    }

    snippets_heading_->show();
    snippets_box_->show();
}

void PaperDetailsWidget::clear_snippets() {
    while (QLayoutItem* item = snippets_layout_->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->deleteLater();
        }
        delete item;
    }
    snippets_heading_->hide();
    snippets_box_->hide();
}

void PaperDetailsWidget::clear() {
    current_details_.reset();
    current_file_path_.clear();
    saved_doi_.clear();
    set_doi_unlocked(false);
    clear_snippets();
    status_badge_label_->hide();
    details_body_->hide();
    empty_label_->show();
}

void PaperDetailsWidget::apply_font(const QFont& base_font) {
    current_font_ = base_font;
    setFont(base_font);
    content_widget_->setFont(base_font);

    // Qt stylesheets block parent->child font propagation on QLabel/QPushButton,
    // so apply the zoomed font explicitly to every child widget.
    for (QLabel* lbl : content_widget_->findChildren<QLabel*>()) {
        lbl->setFont(base_font);
    }
    for (QPushButton* btn : content_widget_->findChildren<QPushButton*>()) {
        btn->setFont(base_font);
    }
    if (doi_edit_ != nullptr) {
        doi_edit_->setFont(base_font);
    }
    if (doi_lock_btn_ != nullptr) {
        doi_lock_btn_->setFont(base_font);
    }
    if (doi_search_btn_ != nullptr) {
        doi_search_btn_->setFont(base_font);
    }
    refresh_doi_icons();

    QFont title_font = base_font;
    title_font.setBold(true);
    if (base_font.pointSizeF() > 0.0) {
        title_font.setPointSizeF(base_font.pointSizeF() + 1.5);
    }
    title_label_->setFont(title_font);

    QFont bold_font = base_font;
    bold_font.setBold(true);
    abstract_heading_->setFont(bold_font);
    snippets_heading_->setFont(bold_font);

    QFont type_font = base_font;
    type_font.setBold(true);
    type_font.setCapitalization(QFont::SmallCaps);
    type_label_->setFont(type_font);

    QFont badge_font = base_font;
    if (base_font.pointSizeF() > 1.0) {
        badge_font.setPointSizeF(std::max(7.5, base_font.pointSizeF() - 1.0));
    }
    badge_font.setBold(true);
    status_badge_label_->setFont(badge_font);
}

void PaperDetailsWidget::set_doi_unlocked(bool unlocked) {
    {
        const QSignalBlocker lock_blocker(doi_lock_btn_);
        doi_lock_btn_->setChecked(unlocked);
    }
    {
        const QSignalBlocker edit_blocker(doi_edit_);
        doi_edit_->setText(saved_doi_);
    }

    doi_val_->setVisible(!unlocked);
    doi_edit_->setVisible(unlocked);
    doi_lock_btn_->setToolTip(
        unlocked ? QStringLiteral("Lock DOI (discard unsaved edit)")
                 : QStringLiteral("Unlock DOI to edit"));

    if (unlocked) {
        doi_edit_->setFocus();
        doi_edit_->selectAll();
    } else if (saved_doi_.isEmpty()) {
        doi_val_->setTextFormat(Qt::PlainText);
        doi_val_->setText(QStringLiteral("(none)"));
        doi_val_->setEnabled(false);
        doi_val_->setToolTip(QStringLiteral("No DOI recorded — click lock icon to enter one"));
    } else {
        const QString doi_url =
            saved_doi_.startsWith(QStringLiteral("http"), Qt::CaseInsensitive)
                ? saved_doi_
                : QStringLiteral("https://doi.org/") + saved_doi_;
        doi_val_->setEnabled(true);
        doi_val_->setTextFormat(Qt::RichText);
        doi_val_->setText(
            QStringLiteral("<a href=\"%1\">%2</a>")
                .arg(doi_url.toHtmlEscaped(), saved_doi_.toHtmlEscaped()));
        doi_val_->setToolTip(doi_url);
    }

    update_doi_controls();
    refresh_doi_icons();
}

void PaperDetailsWidget::update_doi_controls() {
    const QString candidate =
        normalize_doi(doi_lock_btn_->isChecked() ? doi_edit_->text() : saved_doi_);
    const bool valid = is_valid_doi(candidate);
    doi_search_btn_->setEnabled(valid);
    if (valid) {
        doi_search_btn_->setToolTip(
            QStringLiteral("Search CrossRef for \"%1\" & preview update").arg(candidate));
    } else {
        doi_search_btn_->setToolTip(
            QStringLiteral("Unlock and enter a valid DOI (10.xxxx/...) to search CrossRef"));
    }
}

void PaperDetailsWidget::refresh_doi_icons() {
    if (doi_lock_btn_ == nullptr || doi_search_btn_ == nullptr) {
        return;
    }
    const bool unlocked = doi_lock_btn_->isChecked();
    const bool dark = QApplication::palette().color(QPalette::Window).lightness() < 128;
    const QColor normal_fg = QApplication::palette().color(QPalette::ButtonText);
    const QColor unlock_fg = dark ? QColor(0xF5, 0xB0, 0x41) : QColor(0xB4, 0x53, 0x09);

    doi_lock_btn_->setIcon(make_lock_icon(unlocked, unlocked ? unlock_fg : normal_fg));
    doi_search_btn_->setIcon(make_search_icon(normal_fg));
}

void PaperDetailsWidget::add_meta_row(const QString& label_text, QWidget* field_widget) {
    auto* key_label = new QLabel(label_text, details_body_);
    key_label->setObjectName(QStringLiteral("detailsMetaLabel"));
    key_label->setAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->addRow(key_label, field_widget);
}

void PaperDetailsWidget::set_form_row(QLabel* field_label,
                                      const QString& value,
                                      const QString& tooltip) {
    const bool visible = !value.isEmpty();
    field_label->setTextFormat(Qt::PlainText);
    field_label->setText(value);
    field_label->setToolTip(tooltip);
    form_layout_->setRowVisible(field_label, visible);
}

void PaperDetailsWidget::set_rich_form_row(QLabel* field_label,
                                           const QString& html,
                                           const QString& tooltip) {
    const bool visible = !html.trimmed().isEmpty();
    field_label->setTextFormat(Qt::RichText);
    field_label->setText(html);
    field_label->setToolTip(tooltip);
    form_layout_->setRowVisible(field_label, visible);
}

void PaperDetailsWidget::set_link_row(QLabel* field_label,
                                      const QString& display,
                                      const QString& url) {
    const bool visible = !display.isEmpty() && !url.isEmpty();
    if (visible) {
        field_label->setTextFormat(Qt::RichText);
        field_label->setText(
            QStringLiteral("<a href=\"%1\">%2</a>").arg(url.toHtmlEscaped(), display.toHtmlEscaped()));
        field_label->setToolTip(url);
    } else {
        field_label->clear();
        field_label->setToolTip(QString());
    }
    form_layout_->setRowVisible(field_label, visible);
}

}  // namespace mouse
