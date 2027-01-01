#include "doi_crossref_dialog.hpp"

#include "database.hpp"
#include "gemini_client.hpp"
#include "icons.hpp"
#include "secret_store.hpp"
#include "shared_rate_limit.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace mouse {

namespace {

constexpr const char* kDefaultUserAgent =
    "Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)";
constexpr const char* kArxivUserAgent =
    "MouseAcademicClient/0.1 (https://github.com/cako/mouse; "
    "mailto:mouse-app@users.noreply.github.com)";
constexpr std::chrono::milliseconds kArxivMinSpacing{3000};
constexpr std::uint64_t kBucketArxiv = 1;
constexpr std::uint64_t kBucketCrossRef = 2;
constexpr std::uint64_t kBucketOpenLibrary = 3;
constexpr std::uint64_t kBucketGoogleBooks = 4;

[[nodiscard]] std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point>&
rate_limit_map() {
    static std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point> map;
    return map;
}

[[nodiscard]] int rate_limit_wait_ms(std::uint64_t bucket, int min_spacing_ms) {
    if (bucket == 0 || min_spacing_ms <= 0) {
        return 0;
    }
    auto& map = rate_limit_map();
    const auto it = map.find(bucket);
    if (it == map.end()) {
        return 0;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - it->second);
    if (elapsed.count() < min_spacing_ms) {
        return static_cast<int>(min_spacing_ms - elapsed.count());
    }
    return 0;
}

void mark_rate_limit_request(std::uint64_t bucket) {
    if (bucket != 0) {
        rate_limit_map()[bucket] = std::chrono::steady_clock::now();
    }
}

[[nodiscard]] std::optional<int> parse_retry_after_ms(const QNetworkReply* reply) {
    if (reply == nullptr || !reply->hasRawHeader("Retry-After")) {
        return std::nullopt;
    }
    bool ok = false;
    const int secs = QString::fromLatin1(reply->rawHeader("Retry-After")).trimmed().toInt(&ok);
    if (!ok || secs < 0) {
        return std::nullopt;
    }
    return std::min(secs, 30) * 1000;
}

[[nodiscard]] QString isbn_cache_file_path(const QString& isbn13) {
    const QString home = QDir::homePath();
    if (home.isEmpty() || isbn13.isEmpty()) {
        return {};
    }
    return home + QStringLiteral("/.mouse/cache/isbn/") + isbn13 + QStringLiteral(".json");
}

[[nodiscard]] std::optional<CrossRefWork> read_isbn_cache(const QString& isbn13) {
    const QString path = isbn_cache_file_path(isbn13);
    if (path.isEmpty()) {
        return std::nullopt;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject obj = doc.object();
    const QString title = obj.value(QStringLiteral("title")).toString().simplified();
    if (title.isEmpty()) {
        return std::nullopt;
    }
    CrossRefWork work;
    work.title = title;
    work.isbn = normalize_isbn(obj.value(QStringLiteral("isbn")).toString());
    if (work.isbn.isEmpty()) {
        work.isbn = isbn13;
    }
    work.doi = normalize_doi(obj.value(QStringLiteral("doi")).toString());
    work.publication_date = obj.value(QStringLiteral("publication_date")).toString().simplified();
    if (obj.value(QStringLiteral("year")).isDouble()) {
        work.year = obj.value(QStringLiteral("year")).toInt();
    }
    work.publisher = obj.value(QStringLiteral("publisher")).toString().simplified();
    work.abstract_text = obj.value(QStringLiteral("abstract_text")).toString().simplified();
    work.source_name = obj.value(QStringLiteral("source")).toString().simplified();
    if (work.source_name.isEmpty()) {
        work.source_name = QStringLiteral("ISBN Cache");
    }
    work.document_type = QStringLiteral("book");
    for (const QJsonValue& aval : obj.value(QStringLiteral("authors")).toArray()) {
        if (!aval.isObject()) {
            continue;
        }
        const QJsonObject aobj = aval.toObject();
        AuthorName a;
        a.first_name = aobj.value(QStringLiteral("first_name")).toString().simplified();
        a.last_name = aobj.value(QStringLiteral("last_name")).toString().simplified();
        if (!a.first_name.isEmpty() || !a.last_name.isEmpty()) {
            work.authors.push_back(std::move(a));
        }
    }
    for (const QJsonValue& sval : obj.value(QStringLiteral("subjects")).toArray()) {
        const QString s = sval.toString().simplified();
        if (!s.isEmpty()) {
            work.keywords.push_back(s);
        }
    }
    return work;
}

void write_isbn_cache(const CrossRefWork& work) {
    if (work.isbn.isEmpty() || work.title.isEmpty()) {
        return;
    }
    const QString path = isbn_cache_file_path(work.isbn);
    if (path.isEmpty()) {
        return;
    }
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());

    QJsonObject obj;
    obj.insert(QStringLiteral("title"), work.title);
    QJsonArray authors_arr;
    for (const AuthorName& a : work.authors) {
        QJsonObject aobj;
        aobj.insert(QStringLiteral("first_name"), a.first_name);
        aobj.insert(QStringLiteral("last_name"), a.last_name);
        authors_arr.append(aobj);
    }
    obj.insert(QStringLiteral("authors"), authors_arr);
    if (work.year.has_value()) {
        obj.insert(QStringLiteral("year"), *work.year);
    } else {
        obj.insert(QStringLiteral("year"), QJsonValue::Null);
    }
    obj.insert(QStringLiteral("publication_date"),
               work.publication_date.isEmpty() ? QJsonValue::Null : QJsonValue(work.publication_date));
    obj.insert(QStringLiteral("publisher"),
               work.publisher.isEmpty() ? QJsonValue::Null : QJsonValue(work.publisher));
    obj.insert(QStringLiteral("isbn"), work.isbn);
    obj.insert(QStringLiteral("doi"), work.doi.isEmpty() ? QJsonValue::Null : QJsonValue(work.doi));
    obj.insert(QStringLiteral("abstract_text"),
               work.abstract_text.isEmpty() ? QJsonValue::Null : QJsonValue(work.abstract_text));
    QJsonArray subj_arr;
    for (const QString& k : work.keywords) {
        subj_arr.append(k);
    }
    obj.insert(QStringLiteral("subjects"), subj_arr);
    obj.insert(QStringLiteral("source"),
               work.source_name.isEmpty() ? QStringLiteral("ISBN") : work.source_name);

    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    }
}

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

[[nodiscard]] QString strip_arxiv_version(QString id) {
    static const QRegularExpression ver_re(QStringLiteral(R"(v\d+$)"));
    id.remove(ver_re);
    return id;
}

[[nodiscard]] QString short_error_summary(int http_status, const QString& err_str) {
    if (http_status > 0) {
        return QStringLiteral("HTTP %1").arg(http_status);
    }
    return err_str.isEmpty() ? QStringLiteral("network error") : err_str;
}

}  // namespace

DoiCrossRefDialog::DoiCrossRefDialog(std::filesystem::path db_path,
                                     PaperDetails details,
                                     QString initial_identifier,
                                     bool auto_fetch,
                                     QWidget* parent,
                                     LookupMode initial_mode)
    : QDialog(parent),
      db_path_(std::move(db_path)),
      details_(std::move(details)),
      original_doi_(normalize_doi(details_.doi)),
      original_arxiv_id_(normalize_arxiv_id(details_.arxiv_id)),
      original_isbn_(normalize_isbn(details_.isbn)),
      doi_input_(original_doi_),
      arxiv_input_(original_arxiv_id_),
      isbn_input_(original_isbn_),
      doi_unlocked_(original_doi_.isEmpty()),
      arxiv_unlocked_(original_arxiv_id_.isEmpty()),
      isbn_unlocked_(original_isbn_.isEmpty()),
      mode_(initial_mode) {
    setWindowTitle(QStringLiteral("Resolve Metadata (DOI / arXiv / ISBN)"));
    setModal(true);
    resize(800, 640);

    if (mode_ == LookupMode::Doi) {
        const QString clean_initial = normalize_doi(initial_identifier);
        if (!clean_initial.isEmpty()) {
            doi_input_ = clean_initial;
            if (clean_initial.compare(original_doi_, Qt::CaseInsensitive) != 0) {
                doi_unlocked_ = true;
            }
        }
    } else if (mode_ == LookupMode::Arxiv) {
        const QString clean_initial = normalize_arxiv_id(initial_identifier);
        if (!clean_initial.isEmpty()) {
            arxiv_input_ = clean_initial;
            if (clean_initial.compare(original_arxiv_id_, Qt::CaseInsensitive) != 0) {
                arxiv_unlocked_ = true;
            }
        }
    } else {
        const QString clean_initial = normalize_isbn(initial_identifier);
        if (!clean_initial.isEmpty()) {
            isbn_input_ = clean_initial;
            if (clean_initial.compare(original_isbn_, Qt::CaseInsensitive) != 0) {
                isbn_unlocked_ = true;
            }
        }
    }

    nam_ = new QNetworkAccessManager(this);
    gemini_client_ = new GeminiClient(this);
    setup_ui();
    apply_mode_ui();
    populate_preview_table(nullptr);
    update_action_states();

    if (auto_fetch && is_current_input_valid()) {
        QTimer::singleShot(0, this, &DoiCrossRefDialog::fetch_metadata);
    } else if (current_original_id().isEmpty() || unlock_cb_->isChecked()) {
        id_edit_->setFocus();
    } else {
        fetch_btn_->setFocus();
    }
}

DoiCrossRefDialog::~DoiCrossRefDialog() {
    abort_active_fetch();
}

void DoiCrossRefDialog::done(int result) {
    abort_active_fetch();
    QDialog::done(result);
}

void DoiCrossRefDialog::setup_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(
        make_dialog_title_bar(this, QStringLiteral("Resolve Metadata (DOI / arXiv / ISBN)")));

    auto* root = new QVBoxLayout();
    outer->addLayout(root, 1);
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

    auto* mode_row = new QHBoxLayout();
    mode_row->setSpacing(10);
    auto* mode_lbl = new QLabel(QStringLiteral("Lookup by:"), this);
    mode_frame_ = new QFrame(this);
    mode_frame_->setObjectName(QStringLiteral("segmentedControl"));
    auto* seg_layout = new QHBoxLayout(mode_frame_);
    seg_layout->setContentsMargins(2, 2, 2, 2);
    seg_layout->setSpacing(2);

    doi_mode_btn_ = new QToolButton(mode_frame_);
    doi_mode_btn_->setObjectName(QStringLiteral("scopeButton"));
    doi_mode_btn_->setText(QStringLiteral("DOI"));
    doi_mode_btn_->setCheckable(true);

    arxiv_mode_btn_ = new QToolButton(mode_frame_);
    arxiv_mode_btn_->setObjectName(QStringLiteral("scopeButton"));
    arxiv_mode_btn_->setText(QStringLiteral("arXiv"));
    arxiv_mode_btn_->setCheckable(true);

    isbn_mode_btn_ = new QToolButton(mode_frame_);
    isbn_mode_btn_->setObjectName(QStringLiteral("scopeButton"));
    isbn_mode_btn_->setText(QStringLiteral("ISBN"));
    isbn_mode_btn_->setCheckable(true);

    mode_group_ = new QButtonGroup(this);
    mode_group_->setExclusive(true);
    mode_group_->addButton(doi_mode_btn_, 0);
    mode_group_->addButton(arxiv_mode_btn_, 1);
    mode_group_->addButton(isbn_mode_btn_, 2);

    doi_mode_btn_->setChecked(mode_ == LookupMode::Doi);
    arxiv_mode_btn_->setChecked(mode_ == LookupMode::Arxiv);
    isbn_mode_btn_->setChecked(mode_ == LookupMode::Isbn);

    seg_layout->addWidget(doi_mode_btn_);
    seg_layout->addWidget(arxiv_mode_btn_);
    seg_layout->addWidget(isbn_mode_btn_);

    mode_row->addWidget(mode_lbl);
    mode_row->addWidget(mode_frame_);
    mode_row->addStretch(1);
    root->addLayout(mode_row);

    lock_callout_ = new QFrame(this);
    lock_callout_->setObjectName(QStringLiteral("calloutWarning"));
    auto* callout_layout = new QHBoxLayout(lock_callout_);
    callout_layout->setContentsMargins(6, 4, 6, 4);
    callout_layout->setSpacing(8);

    lock_warning_label_ = new QLabel(lock_callout_);
    lock_warning_label_->setObjectName(QStringLiteral("calloutWarningLabel"));
    lock_warning_label_->setWordWrap(true);
    callout_layout->addWidget(lock_warning_label_, 1);
    root->addWidget(lock_callout_);

    auto* id_row = new QHBoxLayout();
    id_row->setSpacing(8);

    id_label_ = new QLabel(this);
    id_edit_ = new QLineEdit(this);
    id_edit_->setFont(ThemeManager::instance().mono_font());

    unlock_cb_ = new QCheckBox(this);

    fetch_btn_ = new QPushButton(QStringLiteral("Fetch Metadata"), this);
    fetch_btn_->setObjectName(QStringLiteral("secondaryButton"));
    fetch_btn_->setIcon(
        icon(IconId::Search, ThemeManager::instance().tokens().text_secondary, 14));
    save_id_btn_ = new QPushButton(this);
    save_id_btn_->setObjectName(QStringLiteral("secondaryButton"));

    id_row->addWidget(id_label_);
    id_row->addWidget(id_edit_, 1);
    id_row->addWidget(unlock_cb_);
    id_row->addWidget(fetch_btn_);
    id_row->addWidget(save_id_btn_);
    root->addLayout(id_row);

    norm_status_label_ = new QLabel(this);
    norm_status_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    root->addWidget(norm_status_label_);

    diff_table_ = new QTableWidget(0, 3, this);
    diff_table_->setHorizontalHeaderLabels(
        {QStringLiteral("Field"), QStringLiteral("Current"), QStringLiteral("Fetched Result")});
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
    replace_refs_cb_ = new QCheckBox(QStringLiteral("Replace parsed references"), this);
    replace_refs_cb_->setChecked(true);
    replace_refs_cb_->setEnabled(false);

    overwrite_abs_cb_ = new QCheckBox(QStringLiteral("Overwrite existing abstract"), this);
    overwrite_abs_cb_->setChecked(details_.abstract_text.trimmed().isEmpty());

    opts_row->addWidget(replace_refs_cb_);
    opts_row->addWidget(overwrite_abs_cb_);
    opts_row->addStretch(1);
    root->addLayout(opts_row);

    fetch_status_label_ = new QLabel(this);
    fetch_status_label_->setObjectName(QStringLiteral("dialogStatusLabel"));
    fetch_status_label_->setProperty("error", false);
    fetch_status_label_->setWordWrap(true);
    root->addWidget(fetch_status_label_);

    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(8);
    cancel_btn_ = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_btn_->setObjectName(QStringLiteral("ghostButton"));
    apply_btn_ = new QPushButton(QStringLiteral("Apply Metadata Update"), this);
    apply_btn_->setObjectName(QStringLiteral("primaryButton"));
    apply_btn_->setEnabled(false);

    btn_row->addStretch(1);
    btn_row->addWidget(cancel_btn_);
    btn_row->addWidget(apply_btn_);
    root->addLayout(btn_row);

    connect(doi_mode_btn_, &QToolButton::clicked, this,
            [this]() { set_lookup_mode(LookupMode::Doi); });
    connect(arxiv_mode_btn_, &QToolButton::clicked, this,
            [this]() { set_lookup_mode(LookupMode::Arxiv); });
    connect(isbn_mode_btn_, &QToolButton::clicked, this,
            [this]() { set_lookup_mode(LookupMode::Isbn); });
    connect(id_edit_, &QLineEdit::textChanged, this,
            &DoiCrossRefDialog::on_identifier_text_changed);
    connect(unlock_cb_, &QCheckBox::toggled, this, &DoiCrossRefDialog::on_unlock_toggled);
    connect(fetch_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::fetch_metadata);
    connect(save_id_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::save_identifier_only);
    connect(apply_btn_, &QPushButton::clicked, this, &DoiCrossRefDialog::apply_metadata_update);
    connect(cancel_btn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        const ThemeTokens& t = ThemeManager::instance().tokens();
        fetch_btn_->setIcon(
            icon(is_fetching_ ? IconId::Hourglass : IconId::Search, t.text_secondary, 14));
    });
}

void DoiCrossRefDialog::set_lookup_mode(LookupMode new_mode) {
    if (new_mode == mode_ || is_fetching_) {
        doi_mode_btn_->setChecked(mode_ == LookupMode::Doi);
        arxiv_mode_btn_->setChecked(mode_ == LookupMode::Arxiv);
        isbn_mode_btn_->setChecked(mode_ == LookupMode::Isbn);
        return;
    }

    if (mode_ == LookupMode::Doi) {
        doi_input_ = id_edit_->text();
        doi_unlocked_ = unlock_cb_->isChecked();
    } else if (mode_ == LookupMode::Arxiv) {
        arxiv_input_ = id_edit_->text();
        arxiv_unlocked_ = unlock_cb_->isChecked();
    } else {
        isbn_input_ = id_edit_->text();
        isbn_unlocked_ = unlock_cb_->isChecked();
    }

    mode_ = new_mode;
    fetched_work_.reset();
    apply_mode_ui();
    populate_preview_table(nullptr);
    update_action_states();
}

void DoiCrossRefDialog::apply_mode_ui() {
    const QSignalBlocker edit_blocker(id_edit_);
    const QSignalBlocker unlock_blocker(unlock_cb_);

    doi_mode_btn_->setChecked(mode_ == LookupMode::Doi);
    arxiv_mode_btn_->setChecked(mode_ == LookupMode::Arxiv);
    isbn_mode_btn_->setChecked(mode_ == LookupMode::Isbn);

    const QString orig = current_original_id();
    const bool unlocked = (mode_ == LookupMode::Doi)
                              ? doi_unlocked_
                              : ((mode_ == LookupMode::Arxiv) ? arxiv_unlocked_ : isbn_unlocked_);
    const QString& text = (mode_ == LookupMode::Doi)
                              ? doi_input_
                              : ((mode_ == LookupMode::Arxiv) ? arxiv_input_ : isbn_input_);

    if (mode_ == LookupMode::Doi) {
        id_label_->setText(QStringLiteral("DOI:"));
        id_edit_->setPlaceholderText(
            QStringLiteral("10.xxxx/... or https://doi.org/10.xxxx/..."));
        unlock_cb_->setText(QStringLiteral("Unlock DOI"));
        save_id_btn_->setText(QStringLiteral("Save DOI Only"));
        if (!orig.isEmpty()) {
            lock_warning_label_->setText(
                QStringLiteral("Locked: this paper already has DOI \"%1\". Check \"Unlock DOI\" "
                               "only if you intentionally want to replace it.")
                    .arg(orig));
        }
        set_status(QStringLiteral(
            "Enter or verify the DOI, click \"Fetch Metadata\" to preview changes across "
            "CrossRef/OpenAlex/DataCite/Semantic Scholar/doi.org, then click \"Apply Metadata Update\"."));
    } else if (mode_ == LookupMode::Arxiv) {
        id_label_->setText(QStringLiteral("arXiv ID:"));
        id_edit_->setPlaceholderText(
            QStringLiteral("2301.00001, hep-th/9901001, or https://arxiv.org/abs/..."));
        unlock_cb_->setText(QStringLiteral("Unlock arXiv ID"));
        save_id_btn_->setText(QStringLiteral("Save arXiv ID Only"));
        if (!orig.isEmpty()) {
            lock_warning_label_->setText(
                QStringLiteral("Locked: this paper already has arXiv ID \"%1\". Check "
                               "\"Unlock arXiv ID\" only if you intentionally want to replace it.")
                    .arg(orig));
        }
        set_status(QStringLiteral(
            "Enter or verify the arXiv ID, click \"Fetch Metadata\" to query arXiv (with "
            "Semantic Scholar fallback), then click \"Apply Metadata Update\"."));
    } else {
        id_label_->setText(QStringLiteral("ISBN:"));
        id_edit_->setPlaceholderText(
            QStringLiteral("978-0-387-33646-6 or 0-387-40122-9"));
        unlock_cb_->setText(QStringLiteral("Unlock ISBN"));
        save_id_btn_->setText(QStringLiteral("Save ISBN Only"));
        if (!orig.isEmpty()) {
            lock_warning_label_->setText(
                QStringLiteral("Locked: this paper already has ISBN \"%1\". Check \"Unlock ISBN\" "
                               "only if you intentionally want to replace it.")
                    .arg(orig));
        }
        set_status(QStringLiteral(
            "Enter or verify the ISBN-10/ISBN-13, click \"Fetch Metadata\" to query "
            "CrossRef/Open Library/Google Books (respecting rate limits & local cache), then click "
            "\"Apply Metadata Update\"."));
    }

    if (!orig.isEmpty()) {
        lock_callout_->show();
        unlock_cb_->show();
        unlock_cb_->setChecked(unlocked);
        id_edit_->setReadOnly(!unlocked);
    } else {
        lock_callout_->hide();
        unlock_cb_->hide();
        unlock_cb_->setChecked(true);
        id_edit_->setReadOnly(false);
    }

    id_edit_->setText(text);
}

QString DoiCrossRefDialog::current_original_id() const {
    if (mode_ == LookupMode::Doi) {
        return original_doi_;
    }
    if (mode_ == LookupMode::Arxiv) {
        return original_arxiv_id_;
    }
    return original_isbn_;
}

QString DoiCrossRefDialog::normalized_current_input() const {
    if (mode_ == LookupMode::Doi) {
        return normalize_doi(id_edit_->text());
    }
    if (mode_ == LookupMode::Arxiv) {
        return normalize_arxiv_id(id_edit_->text());
    }
    return normalize_isbn(id_edit_->text());
}

bool DoiCrossRefDialog::is_current_input_valid() const {
    const QString norm = normalized_current_input();
    if (mode_ == LookupMode::Doi) {
        return is_valid_doi(norm);
    }
    if (mode_ == LookupMode::Arxiv) {
        return is_valid_arxiv_id(norm);
    }
    return is_valid_isbn(norm);
}

void DoiCrossRefDialog::on_identifier_text_changed(const QString&) {
    if (fetched_work_.has_value()) {
        bool matches = false;
        const QString norm = normalized_current_input();
        if (mode_ == LookupMode::Doi) {
            matches = (norm.compare(fetched_work_->doi, Qt::CaseInsensitive) == 0);
        } else if (mode_ == LookupMode::Arxiv) {
            matches = (strip_arxiv_version(norm).compare(
                           strip_arxiv_version(fetched_work_->arxiv_id), Qt::CaseInsensitive) == 0);
        } else {
            matches = (norm == fetched_work_->isbn);
        }
        if (!matches) {
            fetched_work_.reset();
            populate_preview_table(nullptr);
        }
    }
    update_action_states();
}

void DoiCrossRefDialog::on_unlock_toggled(bool unlocked) {
    id_edit_->setReadOnly(!unlocked);
    if (unlocked) {
        id_edit_->setFocus();
        id_edit_->selectAll();
    } else {
        id_edit_->setText(current_original_id());
    }
    update_action_states();
}

void DoiCrossRefDialog::update_action_states() {
    const QString norm = normalized_current_input();
    const bool valid = is_current_input_valid();
    const bool busy = is_fetching_;
    const bool unlocked = unlock_cb_->isChecked();
    const QString orig = current_original_id();
    const bool changed = (norm.compare(orig, Qt::CaseInsensitive) != 0);

    if (mode_ == LookupMode::Doi) {
        if (norm.isEmpty()) {
            norm_status_label_->setText(QStringLiteral("Normalized DOI: (empty)"));
        } else if (valid) {
            norm_status_label_->setText(QStringLiteral("Normalized DOI: %1  ✓").arg(norm));
        } else {
            norm_status_label_->setText(
                QStringLiteral("Normalized DOI: %1  (expected format 10.xxxx/...)").arg(norm));
        }
    } else if (mode_ == LookupMode::Arxiv) {
        if (norm.isEmpty()) {
            norm_status_label_->setText(QStringLiteral("Normalized arXiv ID: (empty)"));
        } else if (valid) {
            norm_status_label_->setText(QStringLiteral("Normalized arXiv ID: %1  ✓").arg(norm));
        } else {
            norm_status_label_->setText(
                QStringLiteral("Normalized arXiv ID: %1  (expected YYMM.NNNNN or cat/YYMMNNN)")
                    .arg(norm));
        }
    } else {
        if (norm.isEmpty()) {
            norm_status_label_->setText(QStringLiteral("Normalized ISBN-13: (empty or invalid checksum)"));
        } else {
            norm_status_label_->setText(QStringLiteral("Normalized ISBN-13: %1  ✓").arg(norm));
        }
    }

    doi_mode_btn_->setEnabled(!busy);
    arxiv_mode_btn_->setEnabled(!busy);
    isbn_mode_btn_->setEnabled(!busy);
    id_edit_->setEnabled(!busy);
    unlock_cb_->setEnabled(!busy);
    fetch_btn_->setEnabled(!busy && valid);
    fetch_btn_->setText(busy ? QStringLiteral("Fetching...") : QStringLiteral("Fetch Metadata"));
    fetch_btn_->setIcon(icon(busy ? IconId::Hourglass : IconId::Search,
                             ThemeManager::instance().tokens().text_secondary, 14));
    save_id_btn_->setEnabled(!busy && unlocked && valid && changed);
    apply_btn_->setEnabled(!busy && fetched_work_.has_value());

    if (fetched_work_.has_value()) {
        const auto ref_count = fetched_work_->references.size();
        const QString src = fetched_work_->source_name.isEmpty() ? QStringLiteral("source")
                                                                 : fetched_work_->source_name;
        replace_refs_cb_->setText(
            QStringLiteral("Replace parsed references from %1 (%2 found)").arg(src).arg(ref_count));
        replace_refs_cb_->setEnabled(ref_count > 0);
        if (ref_count == 0) {
            replace_refs_cb_->setChecked(false);
        }
    } else {
        replace_refs_cb_->setText(QStringLiteral("Replace parsed references"));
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

    const QString incoming_header =
        (work != nullptr && !work->source_name.isEmpty())
            ? QStringLiteral("Fetched (%1)").arg(work->source_name)
            : QStringLiteral("Fetched Result");
    diff_table_->setHorizontalHeaderLabels(
        {QStringLiteral("Field"), QStringLiteral("Current"), incoming_header});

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
        {QStringLiteral("arXiv ID"), details_.arxiv_id, work ? work->arxiv_id : QString()},
        {QStringLiteral("ISBN"), details_.isbn, work ? work->isbn : QString()},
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

void DoiCrossRefDialog::abort_active_fetch() {
    ++fetch_generation_;
    if (active_reply_ != nullptr) {
        disconnect(active_reply_, nullptr, this, nullptr);
        active_reply_->abort();
        active_reply_->deleteLater();
        active_reply_ = nullptr;
    }
    if (gemini_client_ != nullptr) {
        gemini_client_->cancel_all();
    }
    if (is_fetching_) {
        is_fetching_ = false;
        emit fetching_changed(false);
    }
}

void DoiCrossRefDialog::fetch_metadata() {
    const QString norm = normalized_current_input();
    if (!is_current_input_valid()) {
        QString msg;
        if (mode_ == LookupMode::Doi) {
            msg = QStringLiteral("Enter a valid DOI (10.xxxx/...) before fetching.");
        } else if (mode_ == LookupMode::Arxiv) {
            msg = QStringLiteral(
                "Enter a valid arXiv ID (YYMM.NNNNN or cat/YYMMNNN) before fetching.");
        } else {
            msg = QStringLiteral("Enter a valid ISBN-10 or ISBN-13 before fetching.");
        }
        set_status(msg, true);
        return;
    }

    if (mode_ == LookupMode::Isbn) {
        if (auto cached = read_isbn_cache(norm)) {
            fetched_work_ = std::move(*cached);
            populate_preview_table(&*fetched_work_);
            update_action_states();
            set_status(QStringLiteral("Loaded ISBN %1 from local cache (%2). Review changes and "
                                      "click \"Apply Metadata Update\".")
                           .arg(norm, fetched_work_->source_name));
            return;
        }
    }

    const bool was_fetching = is_fetching_;
    ++fetch_generation_;
    if (active_reply_ != nullptr) {
        disconnect(active_reply_, nullptr, this, nullptr);
        active_reply_->abort();
        active_reply_->deleteLater();
        active_reply_ = nullptr;
    }
    if (gemini_client_ != nullptr) {
        gemini_client_->cancel_all();
    }

    pending_steps_.clear();
    step_index_ = 0;
    attempt_errors_.clear();
    last_error_short_.clear();
    all_404_ = true;
    tried_gemini_search_ = false;
    active_fetch_id_ = norm;

    const ResolvedSecret oa_secret = SecretStore::resolve_openalex_api_key();
    const ResolvedSecret s2_secret = SecretStore::resolve_semantic_scholar_api_key();
    const QByteArray s2_header_name =
        s2_secret.value.isEmpty() ? QByteArray{} : QByteArray("x-api-key");
    const QByteArray s2_header_val = s2_secret.value.toUtf8();

    if (mode_ == LookupMode::Doi) {
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(norm, "/"));
        const QString ua = QString::fromLatin1(kDefaultUserAgent);

        QUrl oa_url(QStringLiteral("https://api.openalex.org/works/https://doi.org/") + encoded);
        if (!oa_secret.value.isEmpty()) {
            QUrlQuery q(oa_url);
            q.addQueryItem(QStringLiteral("api_key"), oa_secret.value);
            oa_url.setQuery(q);
        }

        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("CrossRef"),
            .url = QUrl(QStringLiteral("https://api.crossref.org/works/") + encoded),
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_crossref_work_json,
            .is_arxiv = false,
            .min_spacing_ms = 200,
            .rate_limit_bucket = kBucketCrossRef,
            .retries_remaining = 2,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("OpenAlex"),
            .url = oa_url,
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_openalex_work_json,
            .is_arxiv = false,
            .shared_limit = QStringLiteral("openalex"),
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = oa_secret.value.isEmpty() ? std::optional<ApiService>{}
                                                     : std::optional<ApiService>{ApiService::OpenAlex},
            .api_key = oa_secret.value,
            .tried_keys = oa_secret.value.isEmpty() ? std::vector<QString>{}
                                                    : std::vector<QString>{oa_secret.value},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("DataCite"),
            .url = QUrl(QStringLiteral("https://api.datacite.org/dois/") + encoded),
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_datacite_work_json,
            .is_arxiv = false,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("Semantic Scholar"),
            .url = QUrl(
                QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/DOI:") + encoded +
                QStringLiteral("?fields=title,authors,year,venue,publicationVenue,externalIds,"
                               "abstract,publicationTypes,journal,"
                               "references.title,references.authors,references.year,"
                               "references.venue,references.externalIds")),
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_semanticscholar_work_json,
            .is_arxiv = false,
            .extra_header_name = s2_header_name,
            .extra_header_value = s2_header_val,
            .api_service =
                s2_secret.value.isEmpty() ? std::optional<ApiService>{}
                                          : std::optional<ApiService>{ApiService::SemanticScholar},
            .api_key = s2_secret.value,
            .tried_keys = s2_secret.value.isEmpty() ? std::vector<QString>{}
                                                    : std::vector<QString>{s2_secret.value},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("doi.org (CSL-JSON)"),
            .url = QUrl(QStringLiteral("https://doi.org/") + encoded),
            .accept_header = QByteArray("application/vnd.citationstyles.csl+json"),
            .user_agent = ua,
            .parser = &parse_csl_json,
            .is_arxiv = false,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
    } else if (mode_ == LookupMode::Arxiv) {
        const QString base_id = strip_arxiv_version(norm);
        const QString encoded_base =
            QString::fromLatin1(QUrl::toPercentEncoding(base_id, "/"));

        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("arXiv"),
            .url = QUrl(QStringLiteral("https://export.arxiv.org/api/query?id_list=") +
                        encoded_base),
            .accept_header = QByteArray("application/atom+xml, application/xml, text/xml"),
            .user_agent = QString::fromLatin1(kArxivUserAgent),
            .parser = &parse_arxiv_atom_xml,
            .is_arxiv = true,
            .min_spacing_ms = static_cast<int>(kArxivMinSpacing.count()),
            .rate_limit_bucket = kBucketArxiv,
            .retries_remaining = 1,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("Semantic Scholar"),
            .url = QUrl(
                QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/ARXIV:") +
                encoded_base +
                QStringLiteral("?fields=title,authors,year,venue,publicationVenue,externalIds,"
                               "abstract,publicationTypes,journal,"
                               "references.title,references.authors,references.year,"
                               "references.venue,references.externalIds")),
            .accept_header = QByteArray("application/json"),
            .user_agent = QString::fromLatin1(kDefaultUserAgent),
            .parser = &parse_semanticscholar_work_json,
            .is_arxiv = false,
            .min_spacing_ms = 1100,
            .rate_limit_bucket = 0,
            .retries_remaining = 1,
            .extra_header_name = s2_header_name,
            .extra_header_value = s2_header_val,
            .api_service =
                s2_secret.value.isEmpty() ? std::optional<ApiService>{}
                                          : std::optional<ApiService>{ApiService::SemanticScholar},
            .api_key = s2_secret.value,
            .tried_keys = s2_secret.value.isEmpty() ? std::vector<QString>{}
                                                    : std::vector<QString>{s2_secret.value},
        });
    } else {
        const QString ua = QString::fromLatin1(kDefaultUserAgent);

        QUrl cr_url(QStringLiteral("https://api.crossref.org/works"));
        QUrlQuery cr_q;
        cr_q.addQueryItem(
            QStringLiteral("filter"),
            QStringLiteral("isbn:%1,type:book,type:monograph,type:edited-book,"
                           "type:reference-book,type:book-series,type:book-set")
                .arg(norm));
        cr_q.addQueryItem(QStringLiteral("rows"), QStringLiteral("5"));
        cr_url.setQuery(cr_q);

        QUrl ol_url(QStringLiteral("https://openlibrary.org/api/books"));
        QUrlQuery ol_q;
        ol_q.addQueryItem(QStringLiteral("bibkeys"), QStringLiteral("ISBN:") + norm);
        ol_q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        ol_q.addQueryItem(QStringLiteral("jscmd"), QStringLiteral("data"));
        ol_url.setQuery(ol_q);

        QUrl gb_url(QStringLiteral("https://www.googleapis.com/books/v1/volumes"));
        QUrlQuery gb_q;
        gb_q.addQueryItem(QStringLiteral("q"), QStringLiteral("isbn:") + norm);
        gb_url.setQuery(gb_q);

        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("CrossRef (ISBN)"),
            .url = cr_url,
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_crossref_isbn_search_json,
            .is_arxiv = false,
            .min_spacing_ms = 200,
            .rate_limit_bucket = kBucketCrossRef,
            .retries_remaining = 2,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("Open Library"),
            .url = ol_url,
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_open_library_json,
            .is_arxiv = false,
            .min_spacing_ms = 1000,
            .rate_limit_bucket = kBucketOpenLibrary,
            .retries_remaining = 2,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
        pending_steps_.push_back(FetchStep{
            .source_name = QStringLiteral("Google Books"),
            .url = gb_url,
            .accept_header = QByteArray("application/json"),
            .user_agent = ua,
            .parser = &parse_google_books_json,
            .is_arxiv = false,
            .min_spacing_ms = 1000,
            .rate_limit_bucket = kBucketGoogleBooks,
            .retries_remaining = 2,
            .extra_header_name = {},
            .extra_header_value = {},
            .api_service = {},
            .api_key = {},
            .tried_keys = {},
        });
    }

    fetched_work_.reset();
    populate_preview_table(nullptr);
    is_fetching_ = true;
    update_action_states();
    if (!was_fetching) {
        emit fetching_changed(true);
    }

    start_next_step(fetch_generation_);
}

void DoiCrossRefDialog::start_next_step(std::uint64_t generation) {
    if (generation != fetch_generation_) {
        return;
    }
    if (step_index_ >= pending_steps_.size()) {
        if (mode_ == LookupMode::Doi && !tried_gemini_search_) {
            start_gemini_search_fallback(generation);
            return;
        }
        finish_fetch_failure();
        return;
    }

    const FetchStep& step = pending_steps_[step_index_];
    if (step_index_ == 0) {
        set_status(
            QStringLiteral("Fetching %1 from %2...").arg(active_fetch_id_, step.source_name));
    } else {
        const QString& prev_name = pending_steps_[step_index_ - 1].source_name;
        set_status(QStringLiteral("%1 failed (%2). Trying %3...")
                       .arg(prev_name, last_error_short_, step.source_name));
    }

    const int wait_ms = rate_limit_wait_ms(step.rate_limit_bucket, step.min_spacing_ms);
    if (wait_ms > 0) {
        const std::uint64_t bucket = step.rate_limit_bucket;
        set_status(QStringLiteral("Waiting %1 ms for %2 API rate limit...")
                       .arg(wait_ms)
                       .arg(step.source_name));
        QTimer::singleShot(wait_ms, this, [this, generation, bucket]() {
            if (generation != fetch_generation_) {
                return;
            }
            mark_rate_limit_request(bucket);
            dispatch_current_step(generation);
        });
        return;
    }
    mark_rate_limit_request(step.rate_limit_bucket);

    dispatch_current_step(generation);
}

void DoiCrossRefDialog::dispatch_current_step(std::uint64_t generation) {
    if (generation != fetch_generation_ || step_index_ >= pending_steps_.size()) {
        return;
    }
    const FetchStep& step = pending_steps_[step_index_];
    set_status(QStringLiteral("Fetching %1 from %2...").arg(active_fetch_id_, step.source_name));
    if (step.shared_limit.isEmpty()) {
        send_current_step(generation);
        return;
    }
    after_shared_rate_limit(step.shared_limit, kOpenAlexSpacing, this,
                            [this, generation]() { send_current_step(generation); });
}

void DoiCrossRefDialog::send_current_step(std::uint64_t generation) {
    if (generation != fetch_generation_ || step_index_ >= pending_steps_.size()) {
        return;
    }
    const FetchStep& step = pending_steps_[step_index_];
    QNetworkRequest req(step.url);
    req.setHeader(QNetworkRequest::UserAgentHeader, step.user_agent);
    req.setRawHeader("Accept", step.accept_header);
    if (!step.extra_header_name.isEmpty() && !step.extra_header_value.isEmpty()) {
        req.setRawHeader(step.extra_header_name, step.extra_header_value);
    }
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(15000);

    QNetworkReply* reply = nam_->get(req);
    active_reply_ = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation]() {
        if (active_reply_ == reply) {
            active_reply_ = nullptr;
        }
        if (generation != fetch_generation_) {
            reply->deleteLater();
            return;
        }

        const int http_status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const std::optional<int> retry_after_ms = parse_retry_after_ms(reply);
        const QByteArray payload = reply->readAll();
        const QNetworkReply::NetworkError net_err = reply->error();
        const QString err_str = reply->errorString();
        reply->deleteLater();

        const FetchStep& cur_step = pending_steps_[step_index_];
        if (net_err != QNetworkReply::NoError || http_status < 200 || http_status >= 300) {
            if ((http_status == 429 || http_status == 503) && cur_step.retries_remaining > 0 &&
                !cur_step.api_service.has_value()) {
                FetchStep& mut_step = pending_steps_[step_index_];
                const int attempt_num = 3 - mut_step.retries_remaining;
                --mut_step.retries_remaining;
                const int wait_ms =
                    retry_after_ms.value_or(std::min(1000 * (1 << attempt_num), 15000));
                const std::uint64_t bucket = mut_step.rate_limit_bucket;
                set_status(QStringLiteral("%1 returned HTTP %2; retrying in %3 ms...")
                               .arg(mut_step.source_name)
                               .arg(http_status)
                               .arg(wait_ms));
                QTimer::singleShot(wait_ms, this, [this, generation, bucket]() {
                    if (generation != fetch_generation_) {
                        return;
                    }
                    mark_rate_limit_request(bucket);
                    dispatch_current_step(generation);
                });
                return;
            }
            if (http_status == 429 && cur_step.api_service.has_value() &&
                !cur_step.api_key.isEmpty()) {
                SecretStore::report_key_rate_limited(*cur_step.api_service, cur_step.api_key, 65);
                if (cur_step.tried_keys.size() < 6) {
                    const std::vector<QString> candidates =
                        SecretStore::resolve_api_key_values_for_retry(*cur_step.api_service);
                    for (const QString& cand : candidates) {
                        if (std::find(cur_step.tried_keys.begin(), cur_step.tried_keys.end(),
                                      cand) == cur_step.tried_keys.end()) {
                            FetchStep& mut_step = pending_steps_[step_index_];
                            mut_step.api_key = cand;
                            mut_step.tried_keys.push_back(cand);
                            if (*mut_step.api_service == ApiService::OpenAlex) {
                                QUrlQuery q(mut_step.url);
                                q.removeAllQueryItems(QStringLiteral("api_key"));
                                q.addQueryItem(QStringLiteral("api_key"), cand);
                                mut_step.url.setQuery(q);
                            } else if (*mut_step.api_service == ApiService::SemanticScholar) {
                                mut_step.extra_header_name = QByteArray("x-api-key");
                                mut_step.extra_header_value = cand.toUtf8();
                            }
                            set_status(QStringLiteral("Rate limited on %1, retrying with backup key...")
                                           .arg(mut_step.source_name));
                            dispatch_current_step(generation);
                            return;
                        }
                    }
                }
            }
            if (http_status != 404) {
                all_404_ = false;
            }
            last_error_short_ = short_error_summary(http_status, err_str);
            attempt_errors_.append(
                QStringLiteral("%1: %2").arg(cur_step.source_name, last_error_short_));
            ++step_index_;
            start_next_step(generation);
            return;
        }

        auto parsed = cur_step.parser(payload);
        if (!parsed) {
            all_404_ = false;
            last_error_short_ = parsed.error();
            attempt_errors_.append(
                QStringLiteral("%1: %2").arg(cur_step.source_name, parsed.error()));
            ++step_index_;
            start_next_step(generation);
            return;
        }

        fetched_work_ = std::move(*parsed);
        if (mode_ == LookupMode::Doi && fetched_work_->doi.isEmpty()) {
            fetched_work_->doi = active_fetch_id_;
        }
        if (mode_ == LookupMode::Arxiv && fetched_work_->arxiv_id.isEmpty()) {
            fetched_work_->arxiv_id = active_fetch_id_;
        }
        if (mode_ == LookupMode::Isbn && fetched_work_->isbn.isEmpty()) {
            fetched_work_->isbn = active_fetch_id_;
        }
        if (fetched_work_->source_name.isEmpty()) {
            fetched_work_->source_name = cur_step.source_name;
        }
        if (mode_ == LookupMode::Isbn) {
            write_isbn_cache(*fetched_work_);
        }

        if (fetched_work_->references.empty() &&
            cur_step.source_name != QStringLiteral("Semantic Scholar") &&
            (!fetched_work_->arxiv_id.isEmpty() || !fetched_work_->doi.isEmpty())) {
            start_supplemental_references_fetch(generation);
            return;
        }

        finalize_fetch_success();
    });
}

void DoiCrossRefDialog::start_gemini_search_fallback(std::uint64_t generation) {
    if (generation != fetch_generation_ || gemini_client_ == nullptr) {
        finish_fetch_failure();
        return;
    }

    const ResolvedLlmSecret llm_secret = SecretStore::resolve_llm_api_key();
    if (llm_secret.secret.value.isEmpty()) {
        finish_fetch_failure();
        return;
    }

    const LlmProvider provider = (llm_secret.service == ApiService::OpenRouter)
                                     ? LlmProvider::OpenRouter
                                     : GeminiClient::detect_provider_for_key(llm_secret.secret.value);
    const QString search_label = (provider == LlmProvider::OpenRouter)
                                     ? QStringLiteral("OpenRouter (Web Search)")
                                     : QStringLiteral("Gemini (Google Search)");

    tried_gemini_search_ = true;
    set_status(QStringLiteral("All 5 scholarly sources failed. Trying %1...").arg(search_label));

    QString title_hint = details_.title.trimmed();
    if (title_hint.compare(QStringLiteral("Untitled"), Qt::CaseInsensitive) == 0) {
        title_hint.clear();
    }
    QString author_hint;
    if (!details_.authors.empty()) {
        author_hint = details_.authors.front().last_name.trimmed();
    }

    gemini_client_->lookup_doi_with_search(
        provider, llm_secret.secret.value, active_fetch_id_, title_hint, author_hint,
        [this, generation, search_label](
            std::expected<std::optional<CrossRefWork>, QString> res) {
            if (generation != fetch_generation_) {
                return;
            }
            if (res && res->has_value()) {
                fetched_work_ = std::move(**res);
                if (fetched_work_->doi.isEmpty()) {
                    fetched_work_->doi = active_fetch_id_;
                }
                if (fetched_work_->source_name.isEmpty()) {
                    fetched_work_->source_name = search_label;
                }
                finalize_fetch_success();
                return;
            }
            if (res && !res->has_value()) {
                attempt_errors_.append(QStringLiteral("%1: not found").arg(search_label));
            } else if (!res) {
                all_404_ = false;
                attempt_errors_.append(QStringLiteral("%1: %2").arg(search_label, res.error()));
            }
            finish_fetch_failure();
        });
}

void DoiCrossRefDialog::start_supplemental_references_fetch(
    std::uint64_t generation,
    std::vector<QString> tried_s2_keys,
    const QString& override_s2_key) {
    if (generation != fetch_generation_ || !fetched_work_.has_value()) {
        return;
    }

    QString paper_id;
    if (mode_ == LookupMode::Arxiv || !fetched_work_->arxiv_id.isEmpty()) {
        const QString aid =
            fetched_work_->arxiv_id.isEmpty() ? active_fetch_id_ : fetched_work_->arxiv_id;
        paper_id = QStringLiteral("ARXIV:") +
                   QString::fromLatin1(QUrl::toPercentEncoding(strip_arxiv_version(aid), "/"));
    } else if (!fetched_work_->doi.isEmpty()) {
        paper_id = QStringLiteral("DOI:") +
                   QString::fromLatin1(QUrl::toPercentEncoding(fetched_work_->doi, "/"));
    }

    if (paper_id.isEmpty()) {
        finalize_fetch_success();
        return;
    }

    set_status(QStringLiteral("Loaded %1 metadata; fetching cited references from Semantic Scholar...")
                   .arg(fetched_work_->source_name));

    const QUrl url(
        QStringLiteral("https://api.semanticscholar.org/graph/v1/paper/") + paper_id +
        QStringLiteral("?fields=references.title,references.authors,references.year,"
                       "references.venue,references.externalIds"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(kDefaultUserAgent));
    req.setRawHeader("Accept", "application/json");
    const QString active_s2_key =
        override_s2_key.isEmpty() ? SecretStore::resolve_semantic_scholar_api_key().value
                                  : override_s2_key;
    if (!active_s2_key.isEmpty()) {
        req.setRawHeader("x-api-key", active_s2_key.toUtf8());
        if (std::find(tried_s2_keys.begin(), tried_s2_keys.end(), active_s2_key) ==
            tried_s2_keys.end()) {
            tried_s2_keys.push_back(active_s2_key);
        }
    }
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(12000);

    QNetworkReply* reply = nam_->get(req);
    active_reply_ = reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, generation, active_s2_key, tried_keys = std::move(tried_s2_keys)]() {
                if (active_reply_ == reply) {
                    active_reply_ = nullptr;
                }
                if (generation != fetch_generation_) {
                    reply->deleteLater();
                    return;
                }

                const int http_status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QNetworkReply::NetworkError net_err = reply->error();
                reply->deleteLater();

                if (!fetched_work_.has_value()) {
                    return;
                }

                if (http_status == 429 && !active_s2_key.isEmpty()) {
                    SecretStore::report_key_rate_limited(
                        ApiService::SemanticScholar, active_s2_key, 65);
                    if (tried_keys.size() < 6) {
                        const std::vector<QString> candidates =
                            SecretStore::resolve_api_key_values_for_retry(
                                ApiService::SemanticScholar);
                        for (const QString& cand : candidates) {
                            if (std::find(tried_keys.begin(), tried_keys.end(), cand) ==
                                tried_keys.end()) {
                                start_supplemental_references_fetch(generation, tried_keys, cand);
                                return;
                            }
                        }
                    }
                }

                if (net_err == QNetworkReply::NoError && http_status >= 200 && http_status < 300) {
                    auto refs_res = parse_semanticscholar_references_json(payload);
                    if (refs_res && !refs_res->empty()) {
                        fetched_work_->references = std::move(*refs_res);
                        finalize_fetch_success(QStringLiteral(" + Semantic Scholar refs"));
                        return;
                    }
                }

                finalize_fetch_success(
                    QStringLiteral(" (supplemental reference lookup unavailable)"));
            });
}

void DoiCrossRefDialog::finalize_fetch_success(const QString& extra_note) {
    if (!fetched_work_.has_value()) {
        return;
    }

    is_fetching_ = false;
    emit fetching_changed(false);

    populate_preview_table(&*fetched_work_);
    if (!fetched_work_->abstract_text.isEmpty() &&
        details_.abstract_text.trimmed().isEmpty()) {
        overwrite_abs_cb_->setChecked(true);
    }
    if (!fetched_work_->references.empty()) {
        replace_refs_cb_->setChecked(true);
    }

    const QString disp_id =
        (mode_ == LookupMode::Doi) ? fetched_work_->doi : fetched_work_->arxiv_id;
    set_status(QStringLiteral("Preview loaded from %1%2 for %3 (%4 authors, %5 references). "
                              "Review above and click \"Apply Metadata Update\" to save.")
                   .arg(fetched_work_->source_name, extra_note, disp_id)
                   .arg(fetched_work_->authors.size())
                   .arg(fetched_work_->references.size()));
    update_action_states();
}

void DoiCrossRefDialog::finish_fetch_failure() {
    is_fetching_ = false;
    emit fetching_changed(false);

    if (mode_ == LookupMode::Doi) {
        const std::size_t source_count =
            pending_steps_.size() + (tried_gemini_search_ ? 1U : 0U);
        QString msg = QStringLiteral("Lookup failed across all %1 sources (%2).")
                          .arg(source_count)
                          .arg(attempt_errors_.join(QStringLiteral("; ")));
        if (all_404_) {
            msg.append(QStringLiteral(
                " Scholarly APIs returned 404 Not Found — this DOI may not be registered "
                "in the global DOI Handle System."));
            if (!tried_gemini_search_) {
                msg.append(QStringLiteral(
                    " Tip: Configure a Gemini API key in Settings -> API Keys to enable "
                    "Google Search fallback for unregistered DOIs."));
            }
        }
        set_status(msg, true);
    } else {
        set_status(QStringLiteral("Lookup failed across arXiv and Semantic Scholar (%1).")
                       .arg(attempt_errors_.join(QStringLiteral("; "))),
                   true);
    }
    update_action_states();
}

void DoiCrossRefDialog::save_identifier_only() {
    if (!unlock_cb_->isChecked()) {
        return;
    }
    const QString norm = normalized_current_input();
    if (!is_current_input_valid()) {
        QString err_msg;
        if (mode_ == LookupMode::Doi) {
            err_msg = QStringLiteral("Enter a valid DOI before saving.");
        } else if (mode_ == LookupMode::Arxiv) {
            err_msg = QStringLiteral("Enter a valid arXiv ID before saving.");
        } else {
            err_msg = QStringLiteral("Enter a valid ISBN before saving.");
        }
        set_status(err_msg, true);
        return;
    }

    const QString orig = current_original_id();
    const QString label = (mode_ == LookupMode::Doi)
                              ? QStringLiteral("DOI")
                              : ((mode_ == LookupMode::Arxiv) ? QStringLiteral("arXiv ID")
                                                              : QStringLiteral("ISBN"));
    if (!orig.isEmpty() && norm.compare(orig, Qt::CaseInsensitive) != 0) {
        const QPointer<DoiCrossRefDialog> self(this);
        const auto ans = QMessageBox::question(
            this, QStringLiteral("Replace Existing %1?").arg(label),
            QStringLiteral("Replace existing %1 \"%2\" with \"%3\"?").arg(label, orig, norm),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (self.isNull() || ans != QMessageBox::Yes) {
            return;
        }
    }

    const std::string doc_id = details_.id.toUtf8().toStdString();
    const std::string val = norm.toUtf8().toStdString();
    std::expected<void, std::string> res;
    if (mode_ == LookupMode::Doi) {
        res = Database::update_document_doi(db_path_, doc_id, val);
    } else if (mode_ == LookupMode::Arxiv) {
        res = Database::update_document_arxiv_id(db_path_, doc_id, val);
    } else {
        res = Database::update_document_isbn(db_path_, doc_id, val);
    }
    if (!res) {
        set_status(QString::fromStdString(res.error()), true);
        return;
    }
    if (mode_ == LookupMode::Doi) {
        outcome_ = Outcome::SavedDoiOnly;
    } else if (mode_ == LookupMode::Arxiv) {
        outcome_ = Outcome::SavedArxivOnly;
    } else {
        outcome_ = Outcome::SavedIsbnOnly;
    }
    accept();
}

void DoiCrossRefDialog::apply_metadata_update() {
    if (!fetched_work_.has_value()) {
        return;
    }
    QStringList replacements;
    if (!original_doi_.isEmpty() && !fetched_work_->doi.isEmpty() &&
        fetched_work_->doi.compare(original_doi_, Qt::CaseInsensitive) != 0) {
        replacements.append(
            QStringLiteral("DOI \"%1\" with \"%2\"").arg(original_doi_, fetched_work_->doi));
    }
    if (!original_arxiv_id_.isEmpty() && !fetched_work_->arxiv_id.isEmpty() &&
        fetched_work_->arxiv_id.compare(original_arxiv_id_, Qt::CaseInsensitive) != 0) {
        replacements.append(QStringLiteral("arXiv ID \"%1\" with \"%2\"")
                                .arg(original_arxiv_id_, fetched_work_->arxiv_id));
    }
    if (!original_isbn_.isEmpty() && !fetched_work_->isbn.isEmpty() &&
        fetched_work_->isbn.compare(original_isbn_, Qt::CaseInsensitive) != 0) {
        replacements.append(
            QStringLiteral("ISBN \"%1\" with \"%2\"").arg(original_isbn_, fetched_work_->isbn));
    }
    if (!replacements.isEmpty()) {
        const QString src = fetched_work_->source_name.isEmpty() ? QStringLiteral("fetched")
                                                                 : fetched_work_->source_name;
        const QPointer<DoiCrossRefDialog> self(this);
        const auto ans = QMessageBox::question(
            this, QStringLiteral("Replace Existing Identifier & Metadata?"),
            QStringLiteral("Replace existing %1 and apply %2 metadata?")
                .arg(replacements.join(QStringLiteral(" and ")), src),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (self.isNull() || ans != QMessageBox::Yes || !fetched_work_.has_value()) {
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
    applied_source_name_ = fetched_work_->source_name;
    outcome_ = Outcome::AppliedCrossRef;
    accept();
}

}  // namespace mouse
