#include "paper_details_widget.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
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

[[nodiscard]] QLabel* make_value_label(QWidget* parent, bool external_links = false) {
    auto* lbl = new QLabel(parent);
    lbl->setWordWrap(true);
    lbl->setTextInteractionFlags(external_links ? Qt::TextBrowserInteraction
                                                : Qt::TextSelectableByMouse);
    lbl->setOpenExternalLinks(external_links);
    return lbl;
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

    type_label_ = new QLabel(details_body_);
    type_label_->setObjectName(QStringLiteral("docTypeLabel"));
    body->addWidget(type_label_);

    title_label_ = make_value_label(details_body_);
    title_label_->setObjectName(QStringLiteral("detailsTitleLabel"));
    body->addWidget(title_label_);

    form_layout_ = new QFormLayout();
    form_layout_->setContentsMargins(0, 2, 0, 2);
    form_layout_->setHorizontalSpacing(10);
    form_layout_->setVerticalSpacing(5);
    form_layout_->setLabelAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    authors_val_ = make_value_label(details_body_);
    venue_val_ = make_value_label(details_body_);
    date_val_ = make_value_label(details_body_);
    publisher_val_ = make_value_label(details_body_);
    doi_val_ = make_value_label(details_body_, true);
    arxiv_val_ = make_value_label(details_body_, true);
    keywords_val_ = make_value_label(details_body_);
    file_val_ = make_value_label(details_body_);

    add_meta_row(QStringLiteral("Authors:"), authors_val_);
    add_meta_row(QStringLiteral("Venue:"), venue_val_);
    add_meta_row(QStringLiteral("Year:"), date_val_);
    add_meta_row(QStringLiteral("Publisher:"), publisher_val_);
    add_meta_row(QStringLiteral("DOI:"), doi_val_);
    add_meta_row(QStringLiteral("arXiv:"), arxiv_val_);
    add_meta_row(QStringLiteral("Keywords:"), keywords_val_);
    add_meta_row(QStringLiteral("File:"), file_val_);
    body->addLayout(form_layout_);

    auto* actions_row = new QHBoxLayout();
    actions_row->setContentsMargins(0, 2, 0, 2);
    actions_row->setSpacing(6);

    open_btn_ = new QPushButton(QStringLiteral("Open PDF"), details_body_);
    reveal_btn_ = new QPushButton(QStringLiteral("Reveal Folder"), details_body_);
    copy_path_btn_ = new QPushButton(QStringLiteral("Copy Path"), details_body_);

    open_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    reveal_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    copy_path_btn_->setObjectName(QStringLiteral("detailsActionButton"));

    open_btn_->setFocusPolicy(Qt::NoFocus);
    reveal_btn_->setFocusPolicy(Qt::NoFocus);
    copy_path_btn_->setFocusPolicy(Qt::NoFocus);

    actions_row->addWidget(open_btn_);
    actions_row->addWidget(reveal_btn_);
    actions_row->addWidget(copy_path_btn_);
    actions_row->addStretch(1);
    body->addLayout(actions_row);

    auto* relations_row = new QHBoxLayout();
    relations_row->setContentsMargins(0, 0, 0, 2);
    relations_row->setSpacing(6);

    similar_btn_ = new QPushButton(QStringLiteral("Similar"), details_body_);
    references_btn_ = new QPushButton(QStringLiteral("References (0)"), details_body_);
    cited_by_btn_ = new QPushButton(QStringLiteral("Cited By (0)"), details_body_);

    similar_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    references_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    cited_by_btn_->setObjectName(QStringLiteral("detailsActionButton"));

    similar_btn_->setFocusPolicy(Qt::NoFocus);
    references_btn_->setFocusPolicy(Qt::NoFocus);
    cited_by_btn_->setFocusPolicy(Qt::NoFocus);

    similar_btn_->setToolTip(QStringLiteral("Rank all library papers by similarity"));
    references_btn_->setToolTip(QStringLiteral("Papers in your library cited by this paper"));
    cited_by_btn_->setToolTip(QStringLiteral("Papers in your library that cite this paper"));

    relations_row->addWidget(similar_btn_);
    relations_row->addWidget(references_btn_);
    relations_row->addWidget(cited_by_btn_);
    relations_row->addStretch(1);
    body->addLayout(relations_row);

    abstract_heading_ = new QLabel(QStringLiteral("Abstract"), details_body_);
    abstract_heading_->setObjectName(QStringLiteral("detailsAbstractHeading"));
    abstract_val_ = make_value_label(details_body_);
    abstract_val_->setObjectName(QStringLiteral("detailsAbstractText"));
    body->addWidget(abstract_heading_);
    body->addWidget(abstract_val_);
    body->addStretch(1);

    root->addWidget(details_body_, 1);
    setWidget(content_widget_);

    connect(open_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::open_pdf_requested);
    connect(similar_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_similar_requested);
    connect(references_btn_, &QPushButton::clicked, this,
            &PaperDetailsWidget::find_references_requested);
    connect(cited_by_btn_, &QPushButton::clicked, this, &PaperDetailsWidget::find_cited_by_requested);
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

    current_file_path_ = details.file_path;
    type_label_->setText(format_doc_type(details.document_type));
    title_label_->setText(details.title.isEmpty() ? QStringLiteral("(Untitled)") : details.title);

    set_form_row(authors_val_, details.full_authors);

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

    const QString doi_clean = details.doi.trimmed();
    if (doi_clean.isEmpty()) {
        set_link_row(doi_val_, {}, {});
    } else {
        const QString doi_url =
            doi_clean.startsWith(QStringLiteral("http"), Qt::CaseInsensitive)
                ? doi_clean
                : QStringLiteral("https://doi.org/") + doi_clean;
        set_link_row(doi_val_, doi_clean, doi_url);
    }

    const QString arxiv_clean = details.arxiv_id.trimmed();
    if (arxiv_clean.isEmpty()) {
        set_link_row(arxiv_val_, {}, {});
    } else {
        set_link_row(arxiv_val_, QStringLiteral("arXiv:%1").arg(arxiv_clean),
                     QStringLiteral("https://arxiv.org/abs/") + arxiv_clean);
    }

    set_form_row(keywords_val_, details.keywords.trimmed());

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

    similar_btn_->setEnabled(true);
    references_btn_->setText(
        QStringLiteral("References (%1)").arg(details.in_library_references_count));
    references_btn_->setEnabled(details.in_library_references_count > 0);
    cited_by_btn_->setText(
        QStringLiteral("Cited By (%1)").arg(details.in_library_cited_by_count));
    cited_by_btn_->setEnabled(details.in_library_cited_by_count > 0);

    const QString abs_clean = details.abstract_text.trimmed();
    const bool has_abs = !abs_clean.isEmpty();
    abstract_heading_->setVisible(has_abs);
    abstract_val_->setVisible(has_abs);
    abstract_val_->setText(abs_clean);

    verticalScrollBar()->setValue(0);
}

void PaperDetailsWidget::clear() {
    current_file_path_.clear();
    details_body_->hide();
    empty_label_->show();
}

void PaperDetailsWidget::apply_font(const QFont& base_font) {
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

    QFont title_font = base_font;
    title_font.setBold(true);
    if (base_font.pointSizeF() > 0.0) {
        title_font.setPointSizeF(base_font.pointSizeF() + 1.5);
    }
    title_label_->setFont(title_font);

    QFont bold_font = base_font;
    bold_font.setBold(true);
    abstract_heading_->setFont(bold_font);

    QFont type_font = base_font;
    type_font.setBold(true);
    type_font.setCapitalization(QFont::SmallCaps);
    type_label_->setFont(type_font);
}

void PaperDetailsWidget::add_meta_row(const QString& label_text, QLabel* field_label) {
    field_label->setObjectName(QStringLiteral("detailsValueLabel"));
    auto* key_label = new QLabel(label_text, details_body_);
    key_label->setObjectName(QStringLiteral("detailsMetaLabel"));
    key_label->setAlignment(Qt::AlignRight | Qt::AlignTop);
    form_layout_->addRow(key_label, field_label);
}

void PaperDetailsWidget::set_form_row(QLabel* field_label,
                                      const QString& value,
                                      const QString& tooltip) {
    const bool visible = !value.isEmpty();
    field_label->setText(value);
    field_label->setToolTip(tooltip);
    form_layout_->setRowVisible(field_label, visible);
}

void PaperDetailsWidget::set_link_row(QLabel* field_label,
                                      const QString& display,
                                      const QString& url) {
    const bool visible = !display.isEmpty() && !url.isEmpty();
    if (visible) {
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
