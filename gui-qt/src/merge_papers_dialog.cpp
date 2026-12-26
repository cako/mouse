#include "merge_papers_dialog.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QTableWidget>
#include <QVBoxLayout>
#include <unordered_set>

namespace mouse {

namespace {

[[nodiscard]] int choose_default_primary(const std::vector<MergePapersDialog::Candidate>& candidates) {
    int best_idx = 0;
    int best_score = -1;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const PaperDetails& d = candidates[i].details;
        int score = 0;
        if (d.document_type.compare(QStringLiteral("preprint"), Qt::CaseInsensitive) != 0) {
            score += 4;
        }
        if (!d.doi.trimmed().isEmpty()) {
            score += 2;
        }
        if (!d.venue.trimmed().isEmpty()) {
            score += 1;
        }
        if (score > best_score) {
            best_score = score;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

[[nodiscard]] QString infer_initial_role(const PaperDetails& source_details,
                                         const PaperFile& file) {
    const QString raw_role = file.role.trimmed();
    const QString lower_role = raw_role.toLower();
    const QString lower_name = QFileInfo(file.path).fileName().toLower();
    const QString ext = QFileInfo(file.path).suffix().toLower();

    static const QRegularExpression supp_re(
        QStringLiteral("(\\bsupp(lement(ary)?)?\\b|\\bappendix\\b|\\bsm\\b|supporting)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression preprint_re(
        QStringLiteral("(arxiv|preprint|eprint|^\\d{4}\\.\\d{4,5}(v\\d+)?\\.pdf$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression scan_re(
        QStringLiteral("(\\bscan(ned)?\\b|\\bocr\\b)"),
        QRegularExpression::CaseInsensitiveOption);

    if (lower_role.startsWith(QStringLiteral("supplementary")) || supp_re.match(lower_name).hasMatch()) {
        return QStringLiteral("Supplementary");
    }
    if (lower_role == QStringLiteral("presentation")) {
        return QStringLiteral("Presentation");
    }
    if (lower_role == QStringLiteral("preprint")) {
        return QStringLiteral("Preprint");
    }
    if (lower_role.contains(QStringLiteral("conference"))) {
        return QStringLiteral("Conference Proceedings");
    }
    if (lower_role == QStringLiteral("journal") || lower_role == QStringLiteral("published")) {
        return QStringLiteral("Journal");
    }
    // Preserve any existing custom role assigned in a previous merge.
    if (!raw_role.isEmpty() && lower_role != QStringLiteral("canonical") &&
        lower_role != QStringLiteral("primary")) {
        return raw_role;
    }
    if (ext == QStringLiteral("djvu") || ext == QStringLiteral("djv")) {
        return QStringLiteral("DjVu");
    }
    if (scan_re.match(lower_name).hasMatch()) {
        return QStringLiteral("PDF Scan");
    }
    const bool is_source_book =
        source_details.document_type.compare(QStringLiteral("book"), Qt::CaseInsensitive) == 0;
    if (is_source_book) {
        return QStringLiteral("Book");
    }
    const bool is_source_preprint =
        source_details.document_type.compare(QStringLiteral("preprint"), Qt::CaseInsensitive) == 0;
    if (is_source_preprint && file.path == source_details.file_path) {
        return QStringLiteral("Preprint");
    }
    if (source_details.document_type.contains(QStringLiteral("conference"), Qt::CaseInsensitive)) {
        return QStringLiteral("Conference Proceedings");
    }
    if (preprint_re.match(lower_name).hasMatch()) {
        return QStringLiteral("Preprint");
    }
    return QStringLiteral("Journal");
}

[[nodiscard]] QString format_candidate_label(const PaperDetails& d) {
    QStringList parts;
    parts.append(d.title.trimmed().isEmpty() ? QStringLiteral("(Untitled)") : d.title.trimmed());

    QStringList meta;
    if (d.year.has_value()) {
        meta.append(QString::number(*d.year));
    }
    if (!d.venue.trimmed().isEmpty()) {
        meta.append(d.venue.trimmed());
    } else if (!d.document_type.trimmed().isEmpty()) {
        meta.append(d.document_type.trimmed());
    }
    if (!d.doi.trimmed().isEmpty()) {
        meta.append(QStringLiteral("DOI: ") + d.doi.trimmed());
    }
    if (!d.arxiv_id.trimmed().isEmpty()) {
        meta.append(QStringLiteral("arXiv: ") + d.arxiv_id.trimmed());
    }
    const QString file_name = QFileInfo(d.file_path).fileName();
    if (!file_name.isEmpty()) {
        meta.append(file_name);
    }

    if (!meta.isEmpty()) {
        parts.append(meta.join(QStringLiteral("  •  ")));
    }
    return parts.join(QLatin1Char('\n'));
}

}  // namespace

MergePapersDialog::MergePapersDialog(std::vector<Candidate> candidates, QWidget* parent)
    : QDialog(parent), candidates_(std::move(candidates)) {
    setWindowTitle(QStringLiteral("Merge Documents"));
    setModal(true);
    resize(740, 520);
    setup_ui();
}

void MergePapersDialog::setup_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(make_dialog_title_bar(this, QStringLiteral("Merge Documents")));

    auto* root = new QVBoxLayout();
    root->setContentsMargins(16, 14, 16, 14);
    outer->addLayout(root, 1);
    root->setSpacing(12);

    auto* header_label = new QLabel(
        QStringLiteral("Choose the primary record to keep and assign a role to each attached file."),
        this);
    header_label->setWordWrap(true);
    root->addWidget(header_label);

    auto* primary_box = new QGroupBox(QStringLiteral("Primary Record"), this);
    auto* primary_layout = new QVBoxLayout(primary_box);
    primary_layout->setSpacing(8);

    primary_group_ = new QButtonGroup(this);
    const int default_idx = choose_default_primary(candidates_);
    for (std::size_t i = 0; i < candidates_.size(); ++i) {
        auto* radio = new QRadioButton(
            format_candidate_label(candidates_[i].details)
                .replace(QLatin1Char('&'), QStringLiteral("&&")),
            primary_box);
        radio->setChecked(static_cast<int>(i) == default_idx);
        primary_group_->addButton(radio, static_cast<int>(i));
        primary_layout->addWidget(radio);
    }
    root->addWidget(primary_box);

    auto* files_label = new QLabel(QStringLiteral("Attached Files & Roles"), this);
    QFont bold_font = files_label->font();
    bold_font.setBold(true);
    files_label->setFont(bold_font);
    root->addWidget(files_label);

    files_table_ = new QTableWidget(0, 3, this);
    files_table_->setHorizontalHeaderLabels(
        {QStringLiteral("File"), QStringLiteral("Source Record"), QStringLiteral("Role")});
    files_table_->verticalHeader()->setVisible(false);
    files_table_->setSelectionMode(QAbstractItemView::NoSelection);
    files_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    files_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    files_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    files_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);

    std::unordered_set<std::string> seen_paths;
    const QStringList role_options{
        QStringLiteral("Journal"),
        QStringLiteral("Conference Proceedings"),
        QStringLiteral("Preprint"),
        QStringLiteral("Book"),
        QStringLiteral("PDF Scan"),
        QStringLiteral("DjVu"),
        QStringLiteral("eBook"),
        QStringLiteral("Supplementary"),
        QStringLiteral("Presentation"),
        QStringLiteral("Erratum"),
        QStringLiteral("Thesis"),
        QStringLiteral("Manuscript"),
        QStringLiteral("Other"),
    };

    for (const Candidate& cand : candidates_) {
        std::vector<PaperFile> files = cand.files;
        if (files.empty() && !cand.details.file_path.isEmpty()) {
            files.push_back(PaperFile{cand.details.file_path, QStringLiteral("Canonical")});
        }
        const QString source_label =
            cand.details.year.has_value()
                ? QStringLiteral("%1 (%2)").arg(cand.details.title).arg(*cand.details.year)
                : cand.details.title;

        for (const PaperFile& f : files) {
            if (f.path.isEmpty()) {
                continue;
            }
            const std::string key = f.path.toUtf8().toStdString();
            if (!seen_paths.insert(key).second) {
                continue;
            }

            const int row = files_table_->rowCount();
            files_table_->insertRow(row);

            const QString file_name = QFileInfo(f.path).fileName();
            auto* file_item = new QTableWidgetItem(file_name.isEmpty() ? f.path : file_name);
            file_item->setToolTip(f.path);
            files_table_->setItem(row, 0, file_item);

            auto* src_item = new QTableWidgetItem(source_label);
            src_item->setToolTip(source_label);
            files_table_->setItem(row, 1, src_item);

            auto* combo = new QComboBox(files_table_);
            combo->setEditable(true);
            combo->setInsertPolicy(QComboBox::NoInsert);
            combo->addItems(role_options);
            const QString initial_role = infer_initial_role(cand.details, f);
            const int role_idx = combo->findText(initial_role, Qt::MatchFixedString);
            if (role_idx >= 0) {
                combo->setCurrentIndex(role_idx);
            } else {
                combo->setCurrentText(initial_role);
            }
            files_table_->setCellWidget(row, 2, combo);
            files_table_->setRowHeight(row, 34);

            file_rows_.push_back(FileRow{f.path, combo});
        }
    }
    root->addWidget(files_table_, 1);

    auto* info_label = new QLabel(
        QStringLiteral("Missing metadata, citations, and embeddings from secondary records will be "
                       "preserved on the primary record. No files on disk are deleted."),
        this);
    info_label->setWordWrap(true);
    root->addWidget(info_label);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (QPushButton* ok_btn = buttons->button(QDialogButtonBox::Ok)) {
        ok_btn->setText(QStringLiteral("Merge Documents"));
    }
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

QString MergePapersDialog::primary_doc_id() const {
    const int idx = primary_group_ != nullptr ? primary_group_->checkedId() : 0;
    if (idx >= 0 && static_cast<std::size_t>(idx) < candidates_.size()) {
        return candidates_[static_cast<std::size_t>(idx)].details.id;
    }
    return candidates_.empty() ? QString() : candidates_.front().details.id;
}

std::vector<std::string> MergePapersDialog::secondary_doc_ids() const {
    const QString primary = primary_doc_id();
    std::vector<std::string> out;
    for (const Candidate& cand : candidates_) {
        if (cand.details.id != primary) {
            out.push_back(cand.details.id.toUtf8().toStdString());
        }
    }
    return out;
}

std::vector<MergeFileSpec> MergePapersDialog::final_files() const {
    std::vector<MergeFileSpec> out;
    out.reserve(file_rows_.size());
    for (const FileRow& row : file_rows_) {
        const QString raw_role =
            row.role_combo != nullptr ? row.role_combo->currentText().trimmed() : QString();
        const QString role = raw_role.isEmpty() ? QStringLiteral("Other") : raw_role;
        out.push_back(MergeFileSpec{row.file_path, role});
    }
    return out;
}

}  // namespace mouse
