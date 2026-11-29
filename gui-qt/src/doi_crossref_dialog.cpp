#include "doi_crossref_dialog.hpp"

#include "database.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace mouse {

namespace {

[[nodiscard]] QString join_authors(const std::vector<AuthorName>& authors) {
    QStringList names;
    names.reserve(static_cast<qsizetype>(authors.size()));
    for (const AuthorName& a : authors) {
        const QString d = a.display_name();
        if (!d.isEmpty()) {
            names.append(d);
        }
    }
    return names.join(QStringLiteral(", "));
}

[[nodiscard]] QString truncate_preview(const QString& text, qsizetype max_len = 220) {
    const QString clean = text.simplified();
    if (clean.size() <= max_len) {
        return clean;
    }
    return clean.left(max_len - 3) + QStringLiteral("...");
}

}  // namespace

DoiCrossRefDialog::DoiCrossRefDialog(std::filesystem::path db_path,
                                     PaperDetails details,
                                     QString initial_doi,
                                     bool auto_fetch,
                                     QWidget* parent)
    : QDialog(parent),
      db_path_(std::move(db_path)),
      details_(std::move(details)),
      original_doi_(normalize_doi(details_.doi)) {
    setWindowTitle(QStringLiteral("Edit DOI & Re-fetch CrossRef"));
    setModal(true);
    resize(780, 620);

    nam_ = new QNetworkAccessManager(this);
    setup_ui();

    const QString clean_initial = normalize_doi(initial_doi);
    if (!clean_initial.isEmpty()) {
        if (clean_initial.compare(original_doi_, Qt::CaseInsensitive) != 0) {
            unlock_cb_->setChecked(true);
        }
        doi_edit_->setText(clean_initial);
    }

    populate_preview_table(nullptr);
    update_action_states();

    if (auto_fetch && is_valid_doi(normalize_doi(doi_edit_->text()))) {
        QTimer::singleShot(0, this, &DoiCrossRefDialog::fetch_from_crossref);
    } else if (original_doi_.isEmpty() || unlock_cb_->isChecked()) {
        doi_edit_->setFocus();
    } else {
        fetch_btn_->setFocus();
    }
}

DoiCrossRefDialog::~DoiCrossRefDialog() {
    if (active_reply_ != nullptr) {
        disconnect(active_reply_, nullptr, this, nullptr);
        active_reply_->abort();
        active_reply_->deleteLater();
        active_reply_ = nullptr;
    }
}

void DoiCrossRefDialog::setup_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    auto* info_form = new QFormLayout();
    info_form->setHorizontalSpacing(12);
    info_form->setVerticalSpacing(6);

    file_label_ = new QLabel(details_.file_name.isEmpty() ? details_.file_path : details_.file_name,
                             this);
    file_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    file_label_->setFont(ThemeManager::instance().mono_font());
    file_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    file_label_->setWordWrap(true);

    title_label_ =
        new QLabel(details_.title.isEmpty() ? QStringLiteral("(Untitled)") : details_.title, this);
    QFont title_font = title_label_->font();
    title_font.setWeight(QFont::DemiBold);
    title_label_->setFont(title_font);
    title_label_->setWordWrap(true);
    title_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    info_form->addRow(QStringLiteral("File:"), file_label_);
    info_form->addRow(QStringLiteral("Current Title:"), title_label_);
    root->addLayout(info_form);

    lock_callout_ = new QFrame(this);
    lock_callout_->setObjectName(QStringLiteral("calloutWarning"));
    auto* callout_layout = new QHBoxLayout(lock_callout_);
    callout_layout->setContentsMargins(6, 4, 6, 4);
    callout_layout->setSpacing(8);

    lock_warning_label_ = new QLabel(lock_callout_);
    lock_warning_label_->setObjectName(QStringLiteral("calloutWarningLabel"));
    lock_warning_label_->setWordWrap(true);
    callout_layout->addWidget(lock_warning_label_, 1);
    if (!original_doi_.isEmpty()) {
        lock_warning_label_->setText(
            QStringLiteral("Locked: this paper already has DOI \"%1\". Check \"Unlock DOI\" "
                           "only if you intentionally want to replace it.")
                .arg(original_doi_));
    } else {
        lock_callout_->hide();
    }
    root->addWidget(lock_callout_);

    auto* doi_row = new QHBoxLayout();
    doi_row->setSpacing(8);

    auto* doi_lbl = new QLabel(QStringLiteral("DOI:"), this);
    doi_edit_ = new QLineEdit(original_doi_, this);
    doi_edit_->setFont(ThemeManager::instance().mono_font());
    doi_edit_->setPlaceholderText(QStringLiteral("10.xxxx/... or https://doi.org/10.xxxx/..."));

    unlock_cb_ = new QCheckBox(QStringLiteral("Unlock DOI"), this);
    if (!original_doi_.isEmpty()) {
        doi_edit_->setReadOnly(true);
        unlock_cb_->setChecked(false);
    } else {
        doi_edit_->setReadOnly(false);
        unlock_cb_->setChecked(true);
        unlock_cb_->hide();
    }

    fetch_btn_ = new QPushButton(QStringLiteral("Fetch from CrossRef"), this);
    fetch_btn_->setObjectName(QStringLiteral("secondaryButton"));
    fetch_btn_->setIcon(
        icon(IconId::Search, ThemeManager::instance().tokens().text_secondary, 14));
    save_doi_btn_ = new QPushButton(QStringLiteral("Save DOI Only"), this);
    save_doi_btn_->setObjectName(QStringLiteral("secondaryButton"));

    doi_row->addWidget(doi_lbl);
    doi_row->addWidget(doi_edit_, 1);
    doi_row->addWidget(unlock_cb_);
    doi_row->addWidget(fetch_btn_);
    doi_row->addWidget(save_doi_btn_);
    root->addLayout(doi_row);

    norm_status_label_ = new QLabel(this);
    norm_status_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    root->addWidget(norm_status_label_);

    diff_table_ = new QTableWidget(0, 3, this);
    diff_table_->setHorizontalHeaderLabels(
        {QStringLiteral("Field"), QStringLiteral("Current"), QStringLiteral("CrossRef Result")});
    diff_table_->verticalHeader()->setVisible(false);
    diff_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    diff_table_->setSelectionMode(QAbstractItemView::NoSelection);
    diff_table_->setWordWrap(true);
    diff_table_->setAlternatingRowColors(false);
    diff_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    diff_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    diff_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    root->addWidget(diff_table_, 1);

    auto* opts_row = new QHBoxLayout();
    opts_row->setSpacing(14);
    replace_refs_cb_ = new QCheckBox(QStringLiteral("Replace parsed references from CrossRef"), this);
    replace_refs_cb_->setChecked(true);
    replace_refs_cb_->setEnabled(false);

    overwrite_abs_cb_ = new QCheckBox(QStringLiteral("Overwrite existing abstract"), this);
    overwrite_abs_cb_->setChecked(details_.abstract_text.trimmed().isEmpty());

    opts_row->addWidget(replace_refs_cb_);
    opts_row->addWidget(overwrite_abs_cb_);
    opts_row->addStretch(1);
    root->addLayout(opts_row);

    fetch_status_label_ = new QLabel(
        QStringLiteral("Enter or verify the DOI, click \"Fetch from CrossRef\" to preview changes, "
                       "then click \"Apply CrossRef Update\"."),
        this);
    fetch_status_label_->setObjectName(QStringLiteral("dialogStatusLabel"));
    fetch_status_label_->setProperty("error", false);
    fetch_status_label_->setWordWrap(true);
    root->addWidget(fetch_status_label_);

    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(8);
    cancel_btn_ = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_btn_->setObjectName(QStringLiteral("ghostButton"));
    apply_btn_ = new QPushButton(QStringLiteral("Apply CrossRef Update"), this);
    apply_btn_->setObjectName(QStringLiteral("primaryButton"));
    apply_btn_->setEnabled(false);

    btn_row->addStretch(1);
    btn_row->addWidget(cancel_btn_);
    btn_row->addWidget(apply_btn_);
    root->addLayout(btn_row);

    connect(doi_edit_, &QLineEdit::textChanged, this, &DoiCrossRefDialog::on_doi_text_changed);
    connect(unlock_cb_, &QCheckBox::toggled, this, &DoiCrossRefDialog::on_unlock_toggled);
    connect(fetch_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::fetch_from_crossref);
    connect(save_doi_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::save_doi_only);
    connect(apply_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::apply_crossref_update);
    connect(cancel_btn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        const ThemeTokens& t = ThemeManager::instance().tokens();
        const bool busy = (active_reply_ != nullptr);
        fetch_btn_->setIcon(icon(busy ? IconId::Hourglass : IconId::Search, t.text_secondary, 14));
    });
}

void DoiCrossRefDialog::on_doi_text_changed(const QString&) {
    if (fetched_work_.has_value()) {
        const QString norm = normalize_doi(doi_edit_->text());
        if (norm.compare(fetched_work_->doi, Qt::CaseInsensitive) != 0) {
            fetched_work_.reset();
            populate_preview_table(nullptr);
        }
    }
    update_action_states();
}

void DoiCrossRefDialog::on_unlock_toggled(bool unlocked) {
    doi_edit_->setReadOnly(!unlocked);
    if (unlocked) {
        doi_edit_->setFocus();
        doi_edit_->selectAll();
    } else {
        doi_edit_->setText(original_doi_);
    }
    update_action_states();
}

void DoiCrossRefDialog::update_action_states() {
    const QString norm = normalize_doi(doi_edit_->text());
    const bool valid = is_valid_doi(norm);
    const bool busy = (active_reply_ != nullptr);
    const bool unlocked = unlock_cb_->isChecked();
    const bool changed = (norm.compare(original_doi_, Qt::CaseInsensitive) != 0);

    if (norm.isEmpty()) {
        norm_status_label_->setText(QStringLiteral("Normalized DOI: (empty)"));
    } else if (valid) {
        norm_status_label_->setText(QStringLiteral("Normalized DOI: %1  ✓").arg(norm));
    } else {
        norm_status_label_->setText(
            QStringLiteral("Normalized DOI: %1  (expected format 10.xxxx/...)").arg(norm));
    }

    doi_edit_->setEnabled(!busy);
    unlock_cb_->setEnabled(!busy);
    fetch_btn_->setEnabled(!busy && valid);
    fetch_btn_->setText(busy ? QStringLiteral("Fetching...")
                             : QStringLiteral("Fetch from CrossRef"));
    fetch_btn_->setIcon(icon(busy ? IconId::Hourglass : IconId::Search,
                             ThemeManager::instance().tokens().text_secondary, 14));
    save_doi_btn_->setEnabled(!busy && unlocked && valid && changed);
    apply_btn_->setEnabled(!busy && fetched_work_.has_value());

    if (fetched_work_.has_value()) {
        const auto ref_count = fetched_work_->references.size();
        replace_refs_cb_->setText(
            QStringLiteral("Replace parsed references from CrossRef (%1 found)").arg(ref_count));
        replace_refs_cb_->setEnabled(ref_count > 0);
        if (ref_count == 0) {
            replace_refs_cb_->setChecked(false);
        }
    } else {
        replace_refs_cb_->setText(QStringLiteral("Replace parsed references from CrossRef"));
        replace_refs_cb_->setEnabled(false);
    }
}

void DoiCrossRefDialog::set_status(const QString& text, bool is_error) {
    fetch_status_label_->setText(text);
    fetch_status_label_->setProperty("error", is_error);
    fetch_status_label_->style()->unpolish(fetch_status_label_);
    fetch_status_label_->style()->polish(fetch_status_label_);
}

void DoiCrossRefDialog::populate_preview_table(const CrossRefWork* work) {
    struct PreviewRow {
        QString field;
        QString current;
        QString incoming;
    };

    const QString cur_authors = details_.authors.empty() ? details_.full_authors
                                                         : join_authors(details_.authors);
    const QString cur_year =
        details_.year.has_value() ? QString::number(*details_.year) : QString();
    QString cur_vol_pages = details_.volume;
    if (!details_.pages.isEmpty()) {
        if (!cur_vol_pages.isEmpty()) {
            cur_vol_pages.append(QStringLiteral(", "));
        }
        cur_vol_pages.append(QStringLiteral("pp. ") + details_.pages);
    }

    QString new_authors;
    QString new_year;
    QString new_vol_pages;
    QString new_refs;
    if (work != nullptr) {
        new_authors = join_authors(work->authors);
        new_year = work->year.has_value() ? QString::number(*work->year) : work->publication_date;
        new_vol_pages = work->volume;
        if (!work->pages.isEmpty()) {
            if (!new_vol_pages.isEmpty()) {
                new_vol_pages.append(QStringLiteral(", "));
            }
            new_vol_pages.append(QStringLiteral("pp. ") + work->pages);
        }
        new_refs = QString::number(work->references.size());
    }

    const std::vector<PreviewRow> rows{
        {QStringLiteral("DOI"), details_.doi, work ? work->doi : QString()},
        {QStringLiteral("Title"), details_.title, work ? work->title : QString()},
        {QStringLiteral("Authors"), cur_authors, new_authors},
        {QStringLiteral("Year / Date"), cur_year, new_year},
        {QStringLiteral("Venue"), details_.venue, work ? work->venue : QString()},
        {QStringLiteral("Publisher"), details_.publisher, work ? work->publisher : QString()},
        {QStringLiteral("Vol / Pages"), cur_vol_pages, new_vol_pages},
        {QStringLiteral("Type"), details_.document_type, work ? work->document_type : QString()},
        {QStringLiteral("Abstract"), truncate_preview(details_.abstract_text),
         work ? truncate_preview(work->abstract_text) : QString()},
        {QStringLiteral("References"),
         QString::number(details_.total_references_count), new_refs},
    };

    const ThemeTokens& t = ThemeManager::instance().tokens();
    diff_table_->setRowCount(static_cast<int>(rows.size()));
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto& row = rows[static_cast<std::size_t>(r)];
        auto* f_item = new QTableWidgetItem(row.field);
        QFont bf = f_item->font();
        bf.setWeight(QFont::DemiBold);
        f_item->setFont(bf);
        f_item->setForeground(t.text_secondary);

        auto* cur_item =
            new QTableWidgetItem(row.current.isEmpty() ? QStringLiteral("—") : row.current);
        if (row.current.isEmpty()) {
            cur_item->setForeground(t.text_muted);
        }
        auto* new_item =
            new QTableWidgetItem(work == nullptr
                                     ? QStringLiteral("(not fetched)")
                                     : (row.incoming.isEmpty() ? QStringLiteral("—") : row.incoming));

        if (work == nullptr || row.incoming.isEmpty()) {
            new_item->setForeground(t.text_muted);
        } else if (row.current.simplified().compare(row.incoming.simplified(),
                                                    Qt::CaseInsensitive) != 0) {
            QFont inc_font = new_item->font();
            inc_font.setWeight(QFont::DemiBold);
            new_item->setFont(inc_font);
            new_item->setBackground(t.status_success_bg);
            new_item->setForeground(t.status_success);
        }

        diff_table_->setItem(r, 0, f_item);
        diff_table_->setItem(r, 1, cur_item);
        diff_table_->setItem(r, 2, new_item);
    }
    diff_table_->resizeRowsToContents();
}

void DoiCrossRefDialog::fetch_from_crossref() {
    const QString norm = normalize_doi(doi_edit_->text());
    if (!is_valid_doi(norm)) {
        set_status(QStringLiteral("Enter a valid DOI (10.xxxx/...) before fetching."), true);
        return;
    }

    const bool was_busy = (active_reply_ != nullptr);
    if (active_reply_ != nullptr) {
        disconnect(active_reply_, nullptr, this, nullptr);
        active_reply_->abort();
        active_reply_->deleteLater();
        active_reply_ = nullptr;
    }

    const QUrl url(QStringLiteral("https://api.crossref.org/works/") +
                   QString::fromLatin1(QUrl::toPercentEncoding(norm, "/")));
    QNetworkRequest req(url);
    req.setHeader(
        QNetworkRequest::UserAgentHeader,
        QStringLiteral("Mouse/0.1 (https://github.com/cdacosta/mouse; "
                       "mailto:mouse-app@users.noreply.github.com)"));
    req.setRawHeader("Accept", "application/json");
    req.setTransferTimeout(15000);

    set_status(QStringLiteral("Fetching %1 from CrossRef...").arg(norm));
    fetched_work_.reset();
    populate_preview_table(nullptr);

    active_reply_ = nam_->get(req);
    update_action_states();
    if (!was_busy) {
        emit fetching_changed(true);
    }

    connect(active_reply_, &QNetworkReply::finished, this, [this]() {
        QNetworkReply* reply = active_reply_;
        active_reply_ = nullptr;
        emit fetching_changed(false);
        if (reply == nullptr) {
            update_action_states();
            return;
        }

        const int http_status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray payload = reply->readAll();
        const QNetworkReply::NetworkError net_err = reply->error();
        const QString err_str = reply->errorString();
        reply->deleteLater();

        if (net_err != QNetworkReply::NoError || http_status < 200 || http_status >= 300) {
            if (http_status == 404) {
                set_status(QStringLiteral("CrossRef returned 404 Not Found for that DOI."), true);
            } else if (http_status > 0) {
                set_status(QStringLiteral("CrossRef request failed (HTTP %1): %2")
                               .arg(http_status)
                               .arg(err_str),
                           true);
            } else {
                set_status(QStringLiteral("Network error: %1").arg(err_str), true);
            }
            update_action_states();
            return;
        }

        auto parsed = parse_crossref_work_json(payload);
        if (!parsed) {
            set_status(parsed.error(), true);
            update_action_states();
            return;
        }

        fetched_work_ = std::move(*parsed);
        if (fetched_work_->doi.isEmpty()) {
            fetched_work_->doi = normalize_doi(doi_edit_->text());
        }
        populate_preview_table(&*fetched_work_);
        if (!fetched_work_->abstract_text.isEmpty() &&
            details_.abstract_text.trimmed().isEmpty()) {
            overwrite_abs_cb_->setChecked(true);
        }
        if (fetched_work_->references.size() > 0) {
            replace_refs_cb_->setChecked(true);
        }
        set_status(QStringLiteral("Preview loaded for DOI %1 (%2 authors, %3 references). "
                                  "Review above and click \"Apply CrossRef Update\" to save.")
                       .arg(fetched_work_->doi)
                       .arg(fetched_work_->authors.size())
                       .arg(fetched_work_->references.size()));
        update_action_states();
    });
}

void DoiCrossRefDialog::save_doi_only() {
    if (!unlock_cb_->isChecked()) {
        return;
    }
    const QString norm = normalize_doi(doi_edit_->text());
    if (!is_valid_doi(norm)) {
        set_status(QStringLiteral("Enter a valid DOI before saving."), true);
        return;
    }
    if (!original_doi_.isEmpty() &&
        norm.compare(original_doi_, Qt::CaseInsensitive) != 0) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("Replace Existing DOI?"),
            QStringLiteral("Replace existing DOI \"%1\" with \"%2\"?")
                .arg(original_doi_, norm),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            return;
        }
    }

    auto res = Database::update_document_doi(
        db_path_, details_.id.toUtf8().toStdString(), norm.toUtf8().toStdString());
    if (!res) {
        set_status(QString::fromStdString(res.error()), true);
        return;
    }
    outcome_ = Outcome::SavedDoiOnly;
    accept();
}

void DoiCrossRefDialog::apply_crossref_update() {
    if (!fetched_work_.has_value()) {
        return;
    }
    if (!original_doi_.isEmpty() &&
        fetched_work_->doi.compare(original_doi_, Qt::CaseInsensitive) != 0) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("Replace Existing DOI & Metadata?"),
            QStringLiteral("Replace existing DOI \"%1\" with \"%2\" and apply CrossRef metadata?")
                .arg(original_doi_, fetched_work_->doi),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            return;
        }
    }

    auto res = Database::apply_crossref_metadata(
        db_path_, details_.id.toUtf8().toStdString(), *fetched_work_,
        replace_refs_cb_->isChecked(), overwrite_abs_cb_->isChecked());
    if (!res) {
        set_status(QString::fromStdString(res.error()), true);
        return;
    }
    outcome_ = Outcome::AppliedCrossRef;
    accept();
}

}  // namespace mouse
