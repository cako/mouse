#include "import_activity_widget.hpp"
#include "database.hpp"
#include "mouse_cli.hpp"
#include "secret_store.hpp"

#include <sqlite3.h>
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QStyle>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace mouse {

ImportActivityWidget::ImportActivityWidget(std::filesystem::path db_path, QWidget* parent)
    : QWidget(parent), db_path_(std::move(db_path)) {
    setup_ui();
    inbox_watcher_ = new QFileSystemWatcher(this);
    inbox_debounce_timer_ = new QTimer(this);
    inbox_debounce_timer_->setSingleShot(true);
    inbox_debounce_timer_->setInterval(2000);
    connect(inbox_watcher_, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        if (running_) {
            pending_inbox_sync_ = true;
        } else {
            inbox_debounce_timer_->start();
        }
    });
    connect(inbox_debounce_timer_, &QTimer::timeout, this, [this]() {
        if (running_) {
            pending_inbox_sync_ = true;
        } else {
            sync_inbox(/*quiet=*/true);
        }
    });
    reload_inbox_watcher();
    stats_tick_timer_ = new QTimer(this);
    stats_tick_timer_->setInterval(1000);
    connect(stats_tick_timer_, &QTimer::timeout, this, &ImportActivityWidget::update_summary_pill);
    bg_poll_timer_ = new QTimer(this);
    bg_poll_timer_->setInterval(2000);
    connect(bg_poll_timer_, &QTimer::timeout, this, [this]() {
        if (!any_bg_running()) {
            bg_poll_timer_->stop();
            return;
        }
        const int prev_enrich = pending_enrich_count_;
        const int prev_embed = pending_embed_count_;
        refresh_action_states();
        update_summary_pill();
        if (pending_enrich_count_ != prev_enrich || pending_embed_count_ != prev_embed) {
            emit library_changed();
        }
    });
    // Defer DB pending counts + queue seeding until after the main window is visible.
    QTimer::singleShot(50, this, [this]() {
        if (!running_ && !any_bg_running()) {
            refresh_action_states();
        }
    });
}

ImportActivityWidget::~ImportActivityWidget() {
    // Disconnect app signals and block notifications before stopping timers/child processes
    // so QProcess::errorOccurred or finished cannot emit into partially destroyed widgets.
    blockSignals(true);
    if (inbox_debounce_timer_ != nullptr) {
        inbox_debounce_timer_->stop();
        inbox_debounce_timer_->blockSignals(true);
        disconnect(inbox_debounce_timer_, nullptr, this, nullptr);
    }
    if (stats_tick_timer_ != nullptr) {
        stats_tick_timer_->stop();
        stats_tick_timer_->blockSignals(true);
        disconnect(stats_tick_timer_, nullptr, this, nullptr);
    }
    if (bg_poll_timer_ != nullptr) {
        bg_poll_timer_->stop();
        bg_poll_timer_->blockSignals(true);
        disconnect(bg_poll_timer_, nullptr, this, nullptr);
    }
    if (inbox_watcher_ != nullptr) {
        inbox_watcher_->blockSignals(true);
        disconnect(inbox_watcher_, nullptr, this, nullptr);
    }
    auto stop_proc = [this](QProcess* p) {
        if (p != nullptr) {
            p->blockSignals(true);
            disconnect(p, nullptr, this, nullptr);
            if (p->state() != QProcess::NotRunning) {
                p->terminate();
                if (!p->waitForFinished(1500)) {
                    p->kill();
                    p->waitForFinished(500);
                }
            }
        }
    };
    stop_proc(process_);
    for (auto& task : bg_tasks_) {
        stop_proc(task.process);
    }
}

void ImportActivityWidget::setup_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 6, 10, 6);
    root->setSpacing(6);

    auto* header = new QHBoxLayout();
    header->setSpacing(8);

    header_label_ = new QLabel(QStringLiteral("Import Activity"), this);
    header_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QFont hf = header_label_->font();
    hf.setBold(true);
    header_label_->setFont(hf);

    activity_bar_ = new QProgressBar(this);
    activity_bar_->setRange(0, 0);
    activity_bar_->setTextVisible(false);
    activity_bar_->setFixedSize(56, 6);
    activity_bar_->setVisible(false);

    enrich_btn_ = new QPushButton(QStringLiteral("Enrich Pending"), this);
    enrich_btn_->setToolTip(QStringLiteral("Run online metadata + reference enrichment on pending documents"));
    connect(enrich_btn_, &QPushButton::clicked, this, [this]() { enrich_pending(false); });

    embed_btn_ = new QPushButton(QStringLiteral("Embed Pending"), this);
    embed_btn_->setToolTip(QStringLiteral("Generate embeddings for unembedded documents (uses paid API)"));
    connect(embed_btn_, &QPushButton::clicked, this, [this]() { embed_pending(false); });

    clean_dups_btn_ = new QPushButton(QStringLiteral("Clean Duplicates"), this);
    clean_dups_btn_->setToolTip(
        QStringLiteral("Move duplicate files left in Inbox to the system Trash"));
    clean_dups_btn_->setEnabled(false);
    connect(clean_dups_btn_, &QPushButton::clicked, this,
            &ImportActivityWidget::clean_inbox_duplicates);

    clear_btn_ = new QPushButton(QStringLiteral("Clear"), this);
    close_btn_ = new QPushButton(QStringLiteral("Hide"), this);
    connect(clear_btn_, &QPushButton::clicked, this, &ImportActivityWidget::clear_finished);
    connect(close_btn_, &QPushButton::clicked, this, [this]() { set_drawer_visible(false); });

    header->addWidget(header_label_);
    header->addWidget(activity_bar_);
    header->addStretch(1);
    header->addWidget(clean_dups_btn_);
    header->addWidget(enrich_btn_);
    header->addWidget(embed_btn_);
    header->addWidget(clear_btn_);
    header->addWidget(close_btn_);

    table_ = new QTableWidget(0, 3, this);
    table_->setHorizontalHeaderLabels(
        {QStringLiteral("Document / File"), QStringLiteral("Stage"), QStringLiteral("Details")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->setMaximumHeight(180);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_, &QTableWidget::customContextMenuRequested, this,
            &ImportActivityWidget::show_table_context_menu);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
            if (it->row == r && !it->doc_id.isEmpty()) {
                emit reveal_document_requested(it->doc_id);
                return;
            }
        }
    });

    root->addLayout(header);

    auto* bars_row = new QHBoxLayout();
    bars_row->setSpacing(10);
    auto make_mini_bar = [this](const QString& label_text, QProgressBar*& bar_out) {
        auto* lbl = new QLabel(label_text, this);
        lbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        bar_out = new QProgressBar(this);
        bar_out->setTextVisible(true);
        bar_out->setMaximumHeight(14);
        bar_out->setRange(0, 1);
        bar_out->setValue(0);
        bar_out->setFormat(QStringLiteral("0/0"));
        auto* box = new QHBoxLayout();
        box->setSpacing(6);
        box->addWidget(lbl);
        box->addWidget(bar_out, 1);
        return box;
    };
    bars_row->addLayout(make_mini_bar(QStringLiteral("Added"), added_bar_), 1);
    bars_row->addLayout(make_mini_bar(QStringLiteral("Enriched"), enriched_bar_), 1);
    bars_row->addLayout(make_mini_bar(QStringLiteral("Embedded"), embedded_bar_), 1);
    root->addLayout(bars_row);

    root->addWidget(table_, 1);

    stats_label_ = new QLabel(QStringLiteral(""), this);
    stats_label_->setObjectName(QStringLiteral("importStatsLabel"));
    stats_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    root->addWidget(stats_label_);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    status_pill_ = new QToolButton(this);
    status_pill_->setObjectName(QStringLiteral("importStatusPill"));
    status_pill_->setProperty("active", false);
    status_pill_->setAutoRaise(true);
    status_pill_->setVisible(false);
    status_pill_->setToolTip(QStringLiteral("Show or hide import activity"));
    connect(status_pill_, &QToolButton::clicked, this, &ImportActivityWidget::toggle_drawer);
}

ImportActivityWidget::Stage ImportActivityWidget::parse_stage(const QString& raw) {
    if (raw == QLatin1String("added")) {
        return Stage::Added;
    }
    if (raw == QLatin1String("enriched")) {
        return Stage::Enriched;
    }
    if (raw == QLatin1String("embedded")) {
        return Stage::Embedded;
    }
    if (raw == QLatin1String("duplicate")) {
        return Stage::Duplicate;
    }
    if (raw == QLatin1String("needs_review")) {
        return Stage::NeedsReview;
    }
    return Stage::Queued;
}

QString ImportActivityWidget::stage_label(Stage stage) {
    switch (stage) {
        case Stage::Queued:
            return QStringLiteral("Queued");
        case Stage::Added:
            return QStringLiteral("Added");
        case Stage::Enriched:
            return QStringLiteral("Enriched");
        case Stage::Embedded:
            return QStringLiteral("Embedded");
        case Stage::Duplicate:
            return QStringLiteral("Duplicate");
        case Stage::NeedsReview:
            return QStringLiteral("Needs Review");
    }
    return QStringLiteral("Queued");
}

void ImportActivityWidget::import_paths(const QStringList& paths, bool move_files) {
    if (paths.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("import"),
        QStringLiteral("--mode"),
        move_files ? QStringLiteral("move") : QStringLiteral("copy"),
        QStringLiteral("--no-enrich"),
        QStringLiteral("--no-embed"),
        QStringLiteral("--progress-json"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args.append(paths);
    kick_bg_after_import_ = true;
    start_cli(args,
              paths.size() == 1
                  ? QStringLiteral("Importing %1…").arg(QFileInfo(paths.front()).fileName())
                  : QStringLiteral("Importing %1 items…").arg(paths.size()));
}

void ImportActivityWidget::sync_inbox(bool quiet) {
    if (watched_inbox_dir_.isEmpty() || !QFileInfo::exists(watched_inbox_dir_)) {
        if (!quiet) {
            emit status_message(QStringLiteral("Inbox folder is not configured."));
        }
        return;
    }
    QDir inbox_dir(watched_inbox_dir_);
    const QFileInfoList entries = inbox_dir.entryInfoList(
        {QStringLiteral("*.pdf"), QStringLiteral("*.djvu"), QStringLiteral("*.djv")},
        QDir::Files | QDir::Readable, QDir::Time);
    QStringList paths;
    paths.reserve(entries.size());
    for (const QFileInfo& fi : entries) {
        if (!fi.fileName().startsWith(QLatin1Char('.'))) {
            paths.append(fi.absoluteFilePath());
        }
    }
    if (paths.isEmpty()) {
        if (!quiet) {
            emit status_message(QStringLiteral("Inbox is empty."));
        }
        return;
    }
    QStringList args = {
        QStringLiteral("import"),
        QStringLiteral("--mode"),
        QStringLiteral("move"),
        QStringLiteral("--no-enrich"),
        QStringLiteral("--no-embed"),
        QStringLiteral("--progress-json"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args.append(paths);
    kick_bg_after_import_ = true;
    start_cli(args,
              paths.size() == 1
                  ? QStringLiteral("Importing %1 from Inbox…").arg(QFileInfo(paths.front()).fileName())
                  : QStringLiteral("Importing %1 item(s) from Inbox…").arg(paths.size()),
              quiet);
}

void ImportActivityWidget::add_by_identifier(const QString& query) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("lookup"),
        QStringLiteral("--add"),
        QStringLiteral("--progress-json"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args << trimmed;
    start_cli(args, QStringLiteral("Looking up %1…").arg(trimmed), /*quiet=*/false);
}

void ImportActivityWidget::fetch_arxiv_document(const QString& doc_id, bool force) {
    const QString trimmed = doc_id.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("fetch-arxiv"),
        QStringLiteral("--progress-json"),
    };
    if (force) {
        args << QStringLiteral("--force");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args << trimmed;
    start_cli(args, QStringLiteral("Downloading arXiv PDF & .tex…"), /*quiet=*/false);
}

void ImportActivityWidget::import_bibtex(const QString& bib_path, bool groups_as_tags) {
    const QString trimmed = bib_path.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("import-bibtex"),
        QStringLiteral("--progress-json"),
    };
    if (groups_as_tags) {
        args << QStringLiteral("--groups-as-tags");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args << trimmed;
    kick_bg_after_import_ = true;
    start_cli(args,
              QStringLiteral("Importing from BibTeX (%1)…").arg(QFileInfo(trimmed).fileName()),
              /*quiet=*/false);
}

void ImportActivityWidget::enrich_pending(bool force) {
    QStringList args = {
        QStringLiteral("enrich"),
        QStringLiteral("--references"),
    };
    if (force) {
        args << QStringLiteral("--force");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_bg_cli(BgTaskKind::Enrich, args,
                 force ? QStringLiteral("Re-enriching") : QStringLiteral("Enriching"),
                 force ? QStringLiteral("Re-enriching all documents…")
                       : QStringLiteral("Enriching pending documents…"));
}

void ImportActivityWidget::enrich_document(const QString& doc_id, bool force) {
    const QString trimmed = doc_id.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("enrich"),
        QStringLiteral("--references"),
        QStringLiteral("--id"),
        trimmed,
    };
    if (force) {
        args << QStringLiteral("--force");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_bg_cli(BgTaskKind::Enrich, args,
                 force ? QStringLiteral("Re-enriching document")
                       : QStringLiteral("Enriching document"),
                 QStringLiteral("Enriching document metadata and references…"));
}

void ImportActivityWidget::embed_pending(bool force) {
    QStringList args = {
        QStringLiteral("embed"),
    };
    if (force) {
        args << QStringLiteral("--force");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_bg_cli(BgTaskKind::Embed, args,
                 force ? QStringLiteral("Re-embedding") : QStringLiteral("Embedding"),
                 force ? QStringLiteral("Re-embedding all documents…")
                       : QStringLiteral("Embedding pending documents…"));
}

void ImportActivityWidget::embed_document(const QString& doc_id, bool force) {
    const QString trimmed = doc_id.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    QStringList args = {
        QStringLiteral("embed"),
        QStringLiteral("--id"),
        trimmed,
    };
    if (force) {
        args << QStringLiteral("--force");
    }
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_bg_cli(BgTaskKind::Embed, args,
                 force ? QStringLiteral("Re-embedding document")
                       : QStringLiteral("Embedding document"),
                 force ? QStringLiteral("Re-embedding document…")
                       : QStringLiteral("Embedding document…"));
}

void ImportActivityWidget::show_drawer() {
    refresh_action_states();
    if (status_pill_ != nullptr) {
        status_pill_->setVisible(true);
    }
    set_drawer_visible(true);
}

bool ImportActivityWidget::maybe_start_mathpix_catchup() {
    if (mathpix_catchup_attempted_ || running_ || any_bg_running()) {
        return false;
    }
    mathpix_catchup_attempted_ = true;

    if (SecretStore::resolve_mathpix_app_id().value.isEmpty() ||
        SecretStore::resolve_mathpix_app_key().value.isEmpty()) {
        return false;
    }

    // Check remaining monthly quota (mirrors Rust MathpixUsage::load_from UTC YYYY-MM rollover).
    const QString current_month = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM"));
    qint64 remaining_pages = 20000;
    QFile usage_file(QDir::home().filePath(QStringLiteral(".mouse/mathpix_usage.json")));
    if (usage_file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QJsonDocument doc = QJsonDocument::fromJson(usage_file.readAll());
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            const qint64 limit = obj.value(QStringLiteral("page_limit")).toInteger(20000);
            const QString month = obj.value(QStringLiteral("month")).toString();
            const qint64 used = (month == current_month)
                                    ? obj.value(QStringLiteral("pages_used")).toInteger(0)
                                    : 0;
            remaining_pages = std::max<qint64>(0, limit - used);
        }
    }
    if (remaining_pages <= 0) {
        return false;
    }

    int pending_mathpix = 0;
    {
        sqlite3* db_raw = nullptr;
        const int open_rc =
            sqlite3_open_v2(db_path_.string().c_str(), &db_raw, SQLITE_OPEN_READONLY, nullptr);
        SqlitePtr raw_db(db_raw);
        if (open_rc == SQLITE_OK && raw_db) {
            sqlite3_stmt* raw_stmt = nullptr;
            const char* sql =
                "SELECT COUNT(*) FROM documents "
                "WHERE COALESCE(tags, '') LIKE '%\"fulltext:mathpix_pending\"%'";
            if (sqlite3_prepare_v2(raw_db.get(), sql, -1, &raw_stmt, nullptr) == SQLITE_OK) {
                StmtPtr stmt(raw_stmt);
                if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                    pending_mathpix = sqlite3_column_int(stmt.get(), 0);
                }
            }
        }
    }
    if (pending_mathpix <= 0) {
        return false;
    }

    const QStringList args{
        QStringLiteral("fulltext"),
        QStringLiteral("--mathpix"),
        QStringLiteral("--db"),
        QString::fromStdString(db_path_.string()),
    };
    start_bg_cli(
        BgTaskKind::Mathpix, args, QStringLiteral("Mathpix OCR"),
        QStringLiteral("Resuming %1 pending Mathpix OCR document(s)...")
            .arg(pending_mathpix));
    return true;
}

void ImportActivityWidget::resume_pending_if_enabled() {
    refresh_action_states();
    if (running_ || any_bg_running()) {
        return;
    }
    if (auto_enrich_ && pending_enrich_count_ > 0) {
        pending_bg_embed_ = auto_embed_ && has_embedding_key_ && pending_embed_count_ > 0;
        enrich_pending(false);
    } else if (auto_embed_ && has_embedding_key_ && pending_embed_count_ > 0) {
        embed_pending(false);
    } else {
        (void)maybe_start_mathpix_catchup();
    }
}

void ImportActivityWidget::reload_inbox_watcher() {
    if (inbox_watcher_ == nullptr) {
        return;
    }
    QString inbox_dir = QDir::homePath() + QStringLiteral("/Mouseion/Inbox");
    bool watch_enabled = true;
    QFile cfg_file(QDir::homePath() + QStringLiteral("/.mouse/config.json"));
    if (cfg_file.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(cfg_file.readAll());
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            QString raw = obj.value(QStringLiteral("inbox_dir")).toString();
            if (!raw.isEmpty()) {
                if (raw == QLatin1String("~")) {
                    raw = QDir::homePath();
                } else if (raw.startsWith(QLatin1String("~/"))) {
                    raw = QDir::homePath() + raw.mid(1);
                }
                inbox_dir = raw;
            }
            if (obj.contains(QStringLiteral("watch_inbox"))) {
                watch_enabled = obj.value(QStringLiteral("watch_inbox")).toBool(true);
            }
            if (obj.contains(QStringLiteral("auto_enrich"))) {
                auto_enrich_ = obj.value(QStringLiteral("auto_enrich")).toBool(true);
            }
            if (obj.contains(QStringLiteral("auto_embed"))) {
                auto_embed_ = obj.value(QStringLiteral("auto_embed")).toBool(false);
            }
        }
    }

    if (!watch_enabled) {
        const QStringList existing = inbox_watcher_->directories();
        if (!existing.isEmpty()) {
            inbox_watcher_->removePaths(existing);
        }
        watched_inbox_dir_.clear();
        return;
    }

    if (inbox_dir == watched_inbox_dir_ && inbox_watcher_->directories().contains(inbox_dir)) {
        return;
    }
    const QStringList existing = inbox_watcher_->directories();
    if (!existing.isEmpty()) {
        inbox_watcher_->removePaths(existing);
    }
    QDir().mkpath(inbox_dir);
    if (QFileInfo::exists(inbox_dir)) {
        inbox_watcher_->addPath(inbox_dir);
        watched_inbox_dir_ = inbox_dir;
    }
}

void ImportActivityWidget::start_cli(const QStringList& args, const QString& start_msg, bool quiet) {
    if (running_) {
        if (!quiet) {
            emit status_message(
                QStringLiteral("An import is already running — wait for it to finish."));
        }
        return;
    }
    if (process_ != nullptr) {
        disconnect(process_, nullptr, this, nullptr);
        process_->deleteLater();
        process_ = nullptr;
    }

    stdout_buffer_.clear();
    map_updated_ = false;
    running_ = true;
    quiet_run_ = quiet;
    run_timer_.start();
    if (stats_tick_timer_ != nullptr) stats_tick_timer_->start();
    update_action_buttons();

    const QString exe = resolve_mouse_cli();
    auto* proc = new QProcess(this);
    configure_hidden_console(proc);
    process_ = proc;
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    const QPointer<QProcess> proc_guard(proc);

    connect(proc, &QProcess::readyReadStandardOutput, this,
            &ImportActivityWidget::handle_stdout_chunk);
    connect(proc, &QProcess::finished, this,
            [this, proc_guard](int exit_code, QProcess::ExitStatus exit_status) {
                if (proc_guard != process_) {
                    return;
                }
                if (!stdout_buffer_.trimmed().isEmpty()) {
                    handle_json_line(stdout_buffer_);
                    stdout_buffer_.clear();
                }
                const bool was_quiet = quiet_run_;
                running_ = false;
                quiet_run_ = false;
                if (stats_tick_timer_ != nullptr) stats_tick_timer_->stop();
                refresh_action_states();
                update_summary_pill();
                if (exit_status == QProcess::NormalExit && exit_code == 0) {
                    if (!was_quiet) {
                        emit status_message(QStringLiteral("Import finished."));
                    }
                } else if (!was_quiet) {
                    const QString err = proc_guard
                                            ? QString::fromUtf8(proc_guard->readAllStandardError()).trimmed()
                                            : QString();
                    const QString msg =
                        err.isEmpty()
                            ? QStringLiteral("Import exited with code %1.").arg(exit_code)
                            : QStringLiteral("Import failed: %1").arg(err);
                    const QString err_key =
                        QStringLiteral("__cli_error_%1").arg(run_timer_.nsecsElapsed());
                    upsert_row(err_key, Stage::NeedsReview, QStringLiteral("Import failed"), msg);
                    set_drawer_visible(true);
                    emit status_message(msg);
                }
                if (!was_quiet) {
                    emit library_changed();
                }
                const bool should_kick_bg = kick_bg_after_import_;
                kick_bg_after_import_ = false;
                if (pending_inbox_sync_) {
                    pending_inbox_sync_ = false;
                    sync_inbox(/*quiet=*/true);
                }
                if (should_kick_bg) {
                    if (auto_enrich_ && pending_enrich_count_ > 0 &&
                        !is_bg_running(BgTaskKind::Enrich)) {
                        pending_bg_embed_ = auto_embed_ && has_embedding_key_;
                        enrich_pending();
                    } else if (auto_embed_ && pending_embed_count_ > 0 && has_embedding_key_ &&
                               !is_bg_running(BgTaskKind::Embed)) {
                        embed_pending();
                    }
                }
                if (exit_status == QProcess::NormalExit && exit_code == 0 && !running_ &&
                    !any_bg_running() && !pending_bg_embed_ && !pending_inbox_sync_ &&
                    pending_embed_count_ == 0 && !rows_.isEmpty()) {
                    bool has_unembedded_active = false;
                    bool has_embedded = false;
                    for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
                        if (it->stage == Stage::Embedded) {
                            has_embedded = true;
                        } else if (it->stage == Stage::Queued || it->stage == Stage::Added ||
                                   it->stage == Stage::Enriched ||
                                   it->stage == Stage::NeedsReview) {
                            has_unembedded_active = true;
                        }
                    }
                    if (has_embedded && !has_unembedded_active) {
                        set_drawer_visible(false);
                    }
                }
            });
    connect(proc, &QProcess::errorOccurred, this,
            [this, proc_guard](QProcess::ProcessError err) {
                if (proc_guard != process_ || err != QProcess::FailedToStart) {
                    return;
                }
                const bool was_quiet = quiet_run_;
                running_ = false;
                quiet_run_ = false;
                kick_bg_after_import_ = false;
                if (stats_tick_timer_ != nullptr) stats_tick_timer_->stop();
                refresh_action_states();
                update_summary_pill();
                if (!was_quiet) {
                    const QString msg =
                        QStringLiteral("Could not start `mouse` CLI. Build or add it to PATH.");
                    const QString err_key =
                        QStringLiteral("__cli_error_%1").arg(run_timer_.nsecsElapsed());
                    upsert_row(err_key, Stage::NeedsReview, QStringLiteral("CLI start failed"), msg);
                    set_drawer_visible(true);
                    emit status_message(msg);
                }
                if (pending_inbox_sync_) {
                    pending_inbox_sync_ = false;
                    sync_inbox(/*quiet=*/true);
                }
            });

    if (!quiet) {
        if (status_pill_ != nullptr) {
            status_pill_->setVisible(true);
            status_pill_->setText(start_msg);
        }
        set_drawer_visible(true);
        emit status_message(start_msg);
    }
    proc->start(exe, args);
}

bool ImportActivityWidget::is_bg_running(BgTaskKind kind) const noexcept {
    return bg_tasks_[static_cast<std::size_t>(kind)].running;
}

bool ImportActivityWidget::any_bg_running() const noexcept {
    for (const auto& task : bg_tasks_) {
        if (task.running) {
            return true;
        }
    }
    return false;
}

QStringList ImportActivityWidget::active_bg_labels() const {
    QStringList labels;
    for (const auto& task : bg_tasks_) {
        if (task.running && !task.label.isEmpty()) {
            labels << task.label;
        }
    }
    return labels;
}

void ImportActivityWidget::start_bg_cli(BgTaskKind kind,
                                        const QStringList& args,
                                        const QString& task_label,
                                        const QString& start_msg) {
    BgTaskState& task = bg_tasks_[static_cast<std::size_t>(kind)];
    if (task.running) {
        emit status_message(
            QStringLiteral("%1 is already running — wait for it to finish.").arg(task.label));
        return;
    }
    if (task.process != nullptr) {
        disconnect(task.process, nullptr, this, nullptr);
        task.process->deleteLater();
        task.process = nullptr;
    }

    task.running = true;
    task.label = task_label;
    if (bg_poll_timer_ != nullptr && !bg_poll_timer_->isActive()) {
        bg_poll_timer_->start();
    }
    update_action_buttons();
    update_summary_pill();

    const QString exe = resolve_mouse_cli();
    auto* bg_proc = new QProcess(this);
    configure_hidden_console(bg_proc);
    task.process = bg_proc;
    bg_proc->setProcessChannelMode(QProcess::SeparateChannels);
    const QPointer<QProcess> bg_guard(bg_proc);

    connect(bg_proc, &QProcess::finished, this,
            [this, kind, bg_guard, task_label](int exit_code, QProcess::ExitStatus exit_status) {
                BgTaskState& slot = bg_tasks_[static_cast<std::size_t>(kind)];
                if (bg_guard != slot.process) {
                    return;
                }
                const QString err = bg_guard
                                        ? QString::fromUtf8(bg_guard->readAllStandardError()).trimmed()
                                        : QString();
                const bool ok = (exit_status == QProcess::NormalExit && exit_code == 0);
                finish_bg_cli(kind);
                if (ok) {
                    emit status_message(QStringLiteral("%1 finished.").arg(task_label));
                } else {
                    emit status_message(
                        err.isEmpty()
                            ? QStringLiteral("%1 exited with code %2.").arg(task_label).arg(exit_code)
                            : QStringLiteral("%1 failed: %2").arg(task_label, err));
                }
                emit library_changed();
                if (kind == BgTaskKind::Enrich && pending_bg_embed_) {
                    pending_bg_embed_ = false;
                    if (pending_embed_count_ > 0 && has_embedding_key_ &&
                        !is_bg_running(BgTaskKind::Embed)) {
                        embed_pending();
                    }
                }
                if (ok && !running_ && !any_bg_running() && !pending_bg_embed_ &&
                    !pending_inbox_sync_ && pending_embed_count_ == 0) {
                    set_drawer_visible(false);
                }
            });
    connect(bg_proc, &QProcess::errorOccurred, this,
            [this, kind, bg_guard](QProcess::ProcessError err) {
                BgTaskState& slot = bg_tasks_[static_cast<std::size_t>(kind)];
                if (bg_guard != slot.process || err != QProcess::FailedToStart) {
                    return;
                }
                if (kind == BgTaskKind::Enrich) {
                    pending_bg_embed_ = false;
                }
                finish_bg_cli(kind);
                emit status_message(
                    QStringLiteral("Could not start `mouse` CLI. Build or add it to PATH."));
            });

    if (status_pill_ != nullptr) {
        status_pill_->setVisible(true);
    }
    set_drawer_visible(true);
    emit status_message(start_msg);
    bg_proc->start(exe, args);
}

void ImportActivityWidget::finish_bg_cli(BgTaskKind kind) {
    BgTaskState& task = bg_tasks_[static_cast<std::size_t>(kind)];
    task.running = false;
    task.label.clear();
    if (bg_poll_timer_ != nullptr && !any_bg_running()) {
        bg_poll_timer_->stop();
    }
    refresh_action_states();
    update_summary_pill();
}

void ImportActivityWidget::handle_stdout_chunk() {
    if (process_ == nullptr) {
        return;
    }
    stdout_buffer_.append(process_->readAllStandardOutput());
    while (true) {
        const qsizetype nl = stdout_buffer_.indexOf('\n');
        if (nl < 0) {
            break;
        }
        const QByteArray line = stdout_buffer_.left(nl).trimmed();
        stdout_buffer_.remove(0, nl + 1);
        if (!line.isEmpty()) {
            handle_json_line(line);
        }
    }
}

void ImportActivityWidget::handle_json_line(const QByteArray& line) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }
    const QJsonObject obj = doc.object();
    const QString stage_str = obj.value(QStringLiteral("stage")).toString();
    if (stage_str == QLatin1String("map_updated")) {
        map_updated_ = true;
        update_summary_pill();
        emit library_changed();
        return;
    }

    const QString doc_id = obj.value(QStringLiteral("doc_id")).toString();
    const QString file = obj.value(QStringLiteral("file")).toString();
    const QString dest = obj.value(QStringLiteral("dest")).toString();
    const QString title = obj.value(QStringLiteral("title")).toString();
    const QString message = obj.value(QStringLiteral("message")).toString();

    const QString raw_key = !doc_id.isEmpty() ? doc_id : (!file.isEmpty() ? file : dest);
    QString key;
    if (!doc_id.isEmpty() && doc_id_to_key_.contains(doc_id)) {
        key = doc_id_to_key_.value(doc_id);
    } else if (!doc_id.isEmpty() && rows_.contains(doc_id)) {
        key = doc_id;
    } else if (!file.isEmpty() && rows_.contains(file)) {
        key = file;
    } else {
        key = raw_key;
    }
    if (key.isEmpty()) {
        return;
    }
    if (!doc_id.isEmpty()) {
        doc_id_to_key_.insert(doc_id, key);
    }
    const QString label = !title.isEmpty()
                              ? title
                              : QFileInfo(!dest.isEmpty() ? dest : file).fileName();
    const QString detail = !message.isEmpty()
                               ? message
                               : (!dest.isEmpty() ? QFileInfo(dest).fileName() : QString{});

    const Stage stage = parse_stage(stage_str);
    if (quiet_run_) {
        quiet_run_ = false;
        if (status_pill_ != nullptr) {
            status_pill_->setVisible(true);
        }
        set_drawer_visible(true);
    }
    upsert_row(key, stage, label, detail, file, doc_id);
    update_summary_pill();

    if (stage == Stage::Added || stage == Stage::Enriched || stage == Stage::Embedded) {
        emit library_changed();
    }
}

void ImportActivityWidget::upsert_row(const QString& key,
                                      Stage stage,
                                      const QString& label,
                                      const QString& detail,
                                      const QString& source_file,
                                      const QString& doc_id) {
    auto it = rows_.find(key);
    if (it == rows_.end()) {
        const int r = table_->rowCount();
        table_->insertRow(r);
        table_->setItem(r, 0, new QTableWidgetItem(label));
        table_->setItem(r, 1, new QTableWidgetItem(stage_label(stage)));
        table_->setItem(r, 2, new QTableWidgetItem(detail));
        rows_.insert(key, RowState{r, stage, label, detail, source_file, doc_id});
        return;
    }

    it->stage = stage;
    it->label = label;
    it->detail = detail;
    if (!source_file.isEmpty()) {
        it->source_file = source_file;
    }
    if (!doc_id.isEmpty()) {
        it->doc_id = doc_id;
    }
    if (auto* item0 = table_->item(it->row, 0)) {
        item0->setText(label);
    }
    if (auto* item1 = table_->item(it->row, 1)) {
        item1->setText(stage_label(stage));
    }
    if (auto* item2 = table_->item(it->row, 2)) {
        item2->setText(detail);
    }
}

void ImportActivityWidget::show_table_context_menu(const QPoint& pos) {
    const QModelIndex idx = table_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const int r = idx.row();
    QString doc_id;
    QString source_file;
    for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
        if (it->row == r) {
            doc_id = it->doc_id;
            source_file = it->source_file;
            break;
        }
    }

    QMenu menu(this);
    QAction* reveal_act = menu.addAction(QStringLiteral("Reveal in Library"));
    reveal_act->setEnabled(!doc_id.isEmpty());
    QAction* copy_path_act = nullptr;
    if (!source_file.isEmpty()) {
        copy_path_act = menu.addAction(QStringLiteral("Copy File Path"));
    }

    QAction* chosen = menu.exec(table_->viewport()->mapToGlobal(pos));
    if (chosen == reveal_act && !doc_id.isEmpty()) {
        emit reveal_document_requested(doc_id);
    } else if (copy_path_act != nullptr && chosen == copy_path_act) {
        if (QClipboard* cb = QApplication::clipboard()) {
            cb->setText(source_file);
        }
        emit status_message(QStringLiteral("Copied file path"));
    }
}

void ImportActivityWidget::update_activity_indicator() {
    const bool active = running_ || any_bg_running();
    if (activity_bar_ != nullptr) {
        activity_bar_->setVisible(active);
    }
    if (status_pill_ != nullptr) {
        if (status_pill_->property("active").toBool() != active) {
            status_pill_->setProperty("active", active);
            if (QStyle* s = status_pill_->style()) {
                s->unpolish(status_pill_);
                s->polish(status_pill_);
            }
            status_pill_->update();
        }
    }
}

void ImportActivityWidget::update_summary_pill() {
    update_activity_indicator();
    int queued = 0;
    int added = 0;
    int enriched = 0;
    int embedded = 0;
    int dups = 0;
    int review = 0;

    for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
        switch (it->stage) {
            case Stage::Queued:
                ++queued;
                break;
            case Stage::Added:
                ++added;
                break;
            case Stage::Enriched:
                ++enriched;
                break;
            case Stage::Embedded:
                ++embedded;
                break;
            case Stage::Duplicate:
                ++dups;
                break;
            case Stage::NeedsReview:
                ++review;
                break;
        }
    }

    QStringList parts;
    if (queued > 0) parts << QStringLiteral("%1 queued").arg(queued);
    if (added > 0) parts << QStringLiteral("%1 added").arg(added);
    if (enriched > 0) parts << QStringLiteral("%1 enriched").arg(enriched);
    if (embedded > 0) parts << QStringLiteral("%1 embedded").arg(embedded);
    if (dups > 0) parts << QStringLiteral("%1 dup").arg(dups);
    if (review > 0) parts << QStringLiteral("%1 review").arg(review);
    if (map_updated_) parts << QStringLiteral("map updated");

    const int total = queued + added + enriched + embedded + dups + review;
    const int done = enriched + embedded + dups + review;
    const int active_total = queued + added + enriched + embedded;
    const int added_done = added + enriched + embedded;
    const int enriched_done = enriched + embedded;
    const int embedded_done = embedded;

    auto set_bar = [this](QProgressBar* bar, int val, int max_val) {
        if (bar == nullptr) {
            return;
        }
        if (max_val <= 0) {
            bar->setRange(0, 1);
            bar->setValue(0);
            bar->setFormat(QStringLiteral("0/0"));
        } else {
            bar->setRange(0, max_val);
            bar->setValue(std::min(val, max_val));
            bar->setFormat(QStringLiteral("%1/%2").arg(val).arg(max_val));
        }
    };
    set_bar(added_bar_, added_done, active_total);
    set_bar(enriched_bar_, enriched_done, active_total);
    set_bar(embedded_bar_, embedded_done, active_total);

    const int progressed = added + done;

    if (stats_label_ != nullptr) {
        QStringList stats;
        stats << QStringLiteral("Queued: %1").arg(queued)
              << QStringLiteral("Added: %1").arg(added)
              << QStringLiteral("Enriched: %1").arg(enriched)
              << QStringLiteral("Embedded: %1").arg(embedded);
        if (dups > 0) stats << QStringLiteral("Dup: %1").arg(dups);
        if (review > 0) stats << QStringLiteral("Review: %1").arg(review);

        if (run_timer_.isValid()) {
            const qint64 elapsed_ms = run_timer_.elapsed();
            const double elapsed_s = elapsed_ms / 1000.0;
            const int mm = static_cast<int>(elapsed_s) / 60;
            const int ss = static_cast<int>(elapsed_s) % 60;
            stats << QStringLiteral("Elapsed: %1:%2")
                         .arg(mm, 2, 10, QLatin1Char('0'))
                         .arg(ss, 2, 10, QLatin1Char('0'));
            const int completed_for_rate = done > 0 ? done : progressed;
            if (elapsed_s > 1.0 && completed_for_rate > 0) {
                const double per_min = (completed_for_rate / elapsed_s) * 60.0;
                stats << QStringLiteral("%1 /min").arg(per_min, 0, 'f', 1);
                const int remaining = std::max(0, total - done);
                if (running_ && remaining > 0 && done > 0) {
                    const double eta_s = remaining * (elapsed_s / done);
                    const int em = static_cast<int>(eta_s) / 60;
                    const int es = static_cast<int>(eta_s) % 60;
                    stats << QStringLiteral("ETA: %1:%2")
                                 .arg(em, 2, 10, QLatin1Char('0'))
                                 .arg(es, 2, 10, QLatin1Char('0'));
                }
            }
        }
        stats_label_->setText(stats.join(QStringLiteral("  ·  ")));
    }

    if (clean_dups_btn_ != nullptr) {
        int inbox_dup_count = 0;
        const QString inbox_prefix =
            watched_inbox_dir_.isEmpty()
                ? QString()
                : QDir::cleanPath(watched_inbox_dir_) + QLatin1Char('/');
        if (!inbox_prefix.isEmpty()) {
            for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
                if (it->stage != Stage::Duplicate || it->source_file.isEmpty()) {
                    continue;
                }
                const QString cleaned = QDir::cleanPath(it->source_file);
                if (cleaned.startsWith(inbox_prefix) && QFileInfo::exists(cleaned)) {
                    ++inbox_dup_count;
                }
            }
        }
        clean_dups_btn_->setEnabled(!running_ && inbox_dup_count > 0);
        clean_dups_btn_->setText(inbox_dup_count > 0
                                     ? QStringLiteral("Clean Duplicates (%1)").arg(inbox_dup_count)
                                     : QStringLiteral("Clean Duplicates"));
    }

    const QStringList bg_labels = active_bg_labels();
    if (parts.isEmpty()) {
        if (!bg_labels.isEmpty()) {
            QStringList bg_parts;
            bg_parts.reserve(bg_labels.size());
            for (const QString& label : bg_labels) {
                bg_parts << QStringLiteral("%1…").arg(label);
            }
            const QString bg_text = bg_parts.join(QStringLiteral(" · "));
            if (status_pill_ != nullptr) {
                status_pill_->setVisible(true);
                status_pill_->setText(bg_text);
            }
            header_label_->setText(QStringLiteral("Import Activity — %1").arg(bg_text));
            return;
        }
        if (running_) {
            if (status_pill_ != nullptr) {
                status_pill_->setVisible(true);
                status_pill_->setText(QStringLiteral("Working…"));
            }
            header_label_->setText(QStringLiteral("Import Activity"));
            return;
        }
        QStringList pending_parts;
        if (pending_enrich_count_ > 0) {
            pending_parts << QStringLiteral("%1 to enrich").arg(pending_enrich_count_);
        }
        if (pending_embed_count_ > 0 && has_embedding_key_) {
            pending_parts << QStringLiteral("%1 to embed").arg(pending_embed_count_);
        }
        if (!pending_parts.isEmpty()) {
            const QString pending_text = pending_parts.join(QStringLiteral(" · "));
            if (status_pill_ != nullptr) {
                status_pill_->setVisible(true);
                status_pill_->setText(pending_text);
            }
            header_label_->setText(QStringLiteral("Import Activity — %1").arg(pending_text));
            return;
        }
        if (status_pill_ != nullptr) {
            status_pill_->setVisible(isVisible());
            status_pill_->setText(QStringLiteral("Import Activity"));
        }
        header_label_->setText(QStringLiteral("Import Activity"));
        return;
    }

    QString summary = parts.join(QStringLiteral(" · "));
    if (!bg_labels.isEmpty()) {
        QStringList bg_parts;
        bg_parts.reserve(bg_labels.size());
        for (const QString& label : bg_labels) {
            bg_parts << QStringLiteral("%1…").arg(label);
        }
        summary = QStringLiteral("%1 · %2").arg(bg_parts.join(QStringLiteral(" · ")), summary);
    }
    if (status_pill_ != nullptr) {
        status_pill_->setVisible(true);
        status_pill_->setText(running_ ? QStringLiteral("Importing: %1").arg(summary) : summary);
    }
    header_label_->setText(QStringLiteral("Import Activity — %1").arg(summary));
}

void ImportActivityWidget::clean_inbox_duplicates() {
    if (running_ || watched_inbox_dir_.isEmpty()) {
        return;
    }
    const QString inbox_prefix = QDir::cleanPath(watched_inbox_dir_) + QLatin1Char('/');
    int trashed = 0;
    int failed = 0;

    for (auto it = rows_.begin(); it != rows_.end(); ++it) {
        if (it->stage != Stage::Duplicate || it->source_file.isEmpty()) {
            continue;
        }
        const QString cleaned = QDir::cleanPath(it->source_file);
        if (!cleaned.startsWith(inbox_prefix) || !QFileInfo::exists(cleaned)) {
            continue;
        }
        if (QFile::moveToTrash(cleaned)) {
            ++trashed;
            it->detail = QStringLiteral("Moved to Trash");
            if (auto* item2 = table_->item(it->row, 2)) {
                item2->setText(it->detail);
            }
        } else {
            ++failed;
        }
    }

    update_summary_pill();
    if (failed > 0) {
        emit status_message(
            QStringLiteral("Moved %1 duplicate(s) to Trash (%2 failed).").arg(trashed).arg(failed));
    } else if (trashed > 0) {
        emit status_message(
            QStringLiteral("Moved %1 duplicate(s) from Inbox to Trash.").arg(trashed));
    }
}

void ImportActivityWidget::refresh_action_states() {
    int pending_enrich = 0;
    int pending_embed = 0;
    const bool has_key = !SecretStore::resolve_gemini_api_key().value.isEmpty() ||
                         !SecretStore::resolve_openrouter_api_key().value.isEmpty();

    if (!db_path_.empty() && std::filesystem::exists(db_path_)) {
        sqlite3* raw_db_ptr = nullptr;
        const int open_rc =
            sqlite3_open_v2(db_path_.string().c_str(), &raw_db_ptr, SQLITE_OPEN_READONLY, nullptr);
        SqlitePtr raw_db(raw_db_ptr);
        if (open_rc == SQLITE_OK && raw_db) {
            // Pending enrichment matches `mouse enrich --references` default filter.
            const char* enrich_sql =
                "SELECT COUNT(*) FROM documents "
                "WHERE COALESCE(processing_status, '') != 'Enriched' "
                "  AND COALESCE(tags, '') NOT LIKE '%\"enriched_by:api\"%' "
                "  AND COALESCE(tags, '') NOT LIKE '%\"enriched_by:gemini\"%' "
                "  AND COALESCE(tags, '') NOT LIKE '%\"stage2:api\"%' "
                "  AND COALESCE(tags, '') NOT LIKE '%\"stage2:gemini\"%' "
                "  AND COALESCE(tags, '') NOT LIKE '%\"enrich:api_attempted\"%'";
            sqlite3_stmt* raw_stmt = nullptr;
            if (sqlite3_prepare_v2(raw_db.get(), enrich_sql, -1, &raw_stmt, nullptr) == SQLITE_OK) {
                StmtPtr stmt(raw_stmt);
                if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                    pending_enrich = sqlite3_column_int(stmt.get(), 0);
                }
            }

            // Pending embeddings only counts documents that have fulltext to embed.
            const char* embed_sql =
                "SELECT COUNT(*) FROM documents "
                "WHERE (LENGTH(TRIM(COALESCE(fulltext_content, ''))) > 0 "
                "    OR LENGTH(TRIM(COALESCE(pdftotext_content, ''))) > 0 "
                "    OR LENGTH(TRIM(COALESCE(tex_content, ''))) > 0 "
                "    OR LENGTH(TRIM(COALESCE(decompiled_content, ''))) > 0) "
                "  AND id NOT IN ("
                "    SELECT DISTINCT document_id FROM document_chunks "
                "    WHERE model = 'gemini-embedding-2'"
                "  )";
            raw_stmt = nullptr;
            if (sqlite3_prepare_v2(raw_db.get(), embed_sql, -1, &raw_stmt, nullptr) == SQLITE_OK) {
                StmtPtr stmt(raw_stmt);
                if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                    pending_embed = sqlite3_column_int(stmt.get(), 0);
                }
            }
            sync_row_stages_from_db(raw_db.get());
            if (!running_ && !any_bg_running() && rows_.isEmpty()) {
                seed_pending_rows_from_db(raw_db.get(), has_key);
            }
        }
    }

    set_action_states(pending_enrich, pending_embed, has_key);
}

void ImportActivityWidget::seed_pending_rows_from_db(sqlite3* raw_db, bool has_key) {
    if (raw_db == nullptr) {
        return;
    }
    const char* sql =
        "SELECT d.id, COALESCE(d.title, ''), COALESCE(d.file_path, ''), "
        "       (COALESCE(d.processing_status, '') != 'Enriched' "
        "        AND COALESCE(d.tags, '') NOT LIKE '%\"enriched_by:api\"%' "
        "        AND COALESCE(d.tags, '') NOT LIKE '%\"enriched_by:gemini\"%' "
        "        AND COALESCE(d.tags, '') NOT LIKE '%\"stage2:api\"%' "
        "        AND COALESCE(d.tags, '') NOT LIKE '%\"stage2:gemini\"%' "
        "        AND COALESCE(d.tags, '') NOT LIKE '%\"enrich:api_attempted\"%') AS needs_enrich, "
        "       ((LENGTH(TRIM(COALESCE(d.fulltext_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.pdftotext_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.tex_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.decompiled_content, ''))) > 0) "
        "        AND d.id NOT IN (SELECT DISTINCT document_id FROM document_chunks "
        "                         WHERE model = 'gemini-embedding-2')) AS needs_embed "
        "FROM documents d "
        "WHERE (COALESCE(d.processing_status, '') != 'Enriched' "
        "       AND COALESCE(d.tags, '') NOT LIKE '%\"enriched_by:api\"%' "
        "       AND COALESCE(d.tags, '') NOT LIKE '%\"enriched_by:gemini\"%' "
        "       AND COALESCE(d.tags, '') NOT LIKE '%\"stage2:api\"%' "
        "       AND COALESCE(d.tags, '') NOT LIKE '%\"stage2:gemini\"%' "
        "       AND COALESCE(d.tags, '') NOT LIKE '%\"enrich:api_attempted\"%') "
        "   OR (?1 = 1 "
        "       AND (LENGTH(TRIM(COALESCE(d.fulltext_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.pdftotext_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.tex_content, ''))) > 0 "
        "         OR LENGTH(TRIM(COALESCE(d.decompiled_content, ''))) > 0) "
        "       AND d.id NOT IN (SELECT DISTINCT document_id FROM document_chunks "
        "                        WHERE model = 'gemini-embedding-2')) "
        "ORDER BY needs_enrich DESC, d.created_at DESC "
        "LIMIT 50";
    sqlite3_stmt* raw_stmt = nullptr;
    if (sqlite3_prepare_v2(raw_db, sql, -1, &raw_stmt, nullptr) != SQLITE_OK) {
        return;
    }
    StmtPtr stmt_guard(raw_stmt);
    sqlite3_stmt* stmt = stmt_guard.get();
    sqlite3_bind_int(stmt, 1, has_key ? 1 : 0);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char* id_c = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        if (id_c == nullptr) {
            continue;
        }
        const QString doc_id = QString::fromUtf8(id_c);
        if (doc_id.isEmpty() || doc_id_to_key_.contains(doc_id)) {
            continue;
        }
        const char* title_c = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        const char* path_c = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
        const bool needs_enrich = sqlite3_column_int(stmt, 3) != 0;
        const bool needs_embed = sqlite3_column_int(stmt, 4) != 0 && has_key;
        if (!needs_enrich && !needs_embed) {
            continue;
        }

        const QString title = title_c ? QString::fromUtf8(title_c).trimmed() : QString();
        const QString path = path_c ? QString::fromUtf8(path_c) : QString();
        const QString label = !title.isEmpty() ? title : QFileInfo(path).fileName();
        const Stage stage = needs_enrich ? Stage::Added : Stage::Enriched;
        QString detail;
        if (needs_enrich && needs_embed) {
            detail = QStringLiteral("Pending enrichment & embedding");
        } else if (needs_enrich) {
            detail = QStringLiteral("Pending enrichment");
        } else {
            detail = QStringLiteral("Pending embedding");
        }
        doc_id_to_key_.insert(doc_id, doc_id);
        upsert_row(doc_id, stage, label, detail, path, doc_id);
    }
}

void ImportActivityWidget::sync_row_stages_from_db(sqlite3* raw_db) {
    if (raw_db == nullptr || doc_id_to_key_.isEmpty()) {
        return;
    }
    const char* row_sql =
        "SELECT d.processing_status, COALESCE(d.tags, ''), "
        "       EXISTS(SELECT 1 FROM document_chunks c "
        "              WHERE c.document_id = d.id AND c.model = 'gemini-embedding-2') "
        "FROM documents d WHERE d.id = ?1 LIMIT 1";
    sqlite3_stmt* raw_stmt = nullptr;
    if (sqlite3_prepare_v2(raw_db, row_sql, -1, &raw_stmt, nullptr) != SQLITE_OK) {
        return;
    }
    StmtPtr stmt_guard(raw_stmt);
    sqlite3_stmt* stmt = stmt_guard.get();

    bool changed = false;
    for (auto it = doc_id_to_key_.cbegin(); it != doc_id_to_key_.cend(); ++it) {
        auto row_it = rows_.find(it.value());
        if (row_it == rows_.end()) {
            continue;
        }
        if (row_it->stage == Stage::Duplicate || row_it->stage == Stage::NeedsReview ||
            row_it->stage == Stage::Embedded) {
            continue;
        }

        const QByteArray id_utf8 = it.key().toUtf8();
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_text(stmt, 1, id_utf8.constData(), static_cast<int>(id_utf8.size()),
                          SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            continue;
        }

        const char* status_c = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        const char* tags_c = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        const bool has_embed = sqlite3_column_int(stmt, 2) != 0;
        const QString status = status_c ? QString::fromUtf8(status_c) : QString();
        const QString tags = tags_c ? QString::fromUtf8(tags_c) : QString();

        const bool is_enriched =
            (status == QLatin1String("Enriched")) ||
            tags.contains(QLatin1String("\"enriched_by:api\"")) ||
            tags.contains(QLatin1String("\"enriched_by:gemini\"")) ||
            tags.contains(QLatin1String("\"stage2:api\"")) ||
            tags.contains(QLatin1String("\"stage2:gemini\""));

        Stage next = row_it->stage;
        if (has_embed) {
            next = Stage::Embedded;
        } else if (is_enriched && (row_it->stage == Stage::Queued || row_it->stage == Stage::Added)) {
            next = Stage::Enriched;
        }

        if (next != row_it->stage) {
            row_it->stage = next;
            if (auto* item1 = table_->item(row_it->row, 1)) {
                item1->setText(stage_label(next));
            }
            changed = true;
        }
    }

    if (changed) {
        update_summary_pill();
    }
}

void ImportActivityWidget::set_action_states(int pending_enrich_count,
                                             int pending_embed_count,
                                             bool has_embedding_key) {
    pending_enrich_count_ = std::max(0, pending_enrich_count);
    pending_embed_count_ = std::max(0, pending_embed_count);
    has_embedding_key_ = has_embedding_key;
    update_action_buttons();
    update_summary_pill();
}

void ImportActivityWidget::update_action_buttons() {
    const bool enrich_busy = running_ || is_bg_running(BgTaskKind::Enrich);
    const bool embed_busy = running_ || is_bg_running(BgTaskKind::Embed);
    if (enrich_btn_ != nullptr) {
        const bool enable = !enrich_busy && pending_enrich_count_ > 0;
        enrich_btn_->setEnabled(enable);
        if (is_bg_running(BgTaskKind::Enrich)) {
            enrich_btn_->setToolTip(QStringLiteral("Enrichment is currently running"));
        } else if (running_) {
            enrich_btn_->setToolTip(QStringLiteral("Wait for the current import to finish"));
        } else if (pending_enrich_count_ == 0) {
            enrich_btn_->setToolTip(QStringLiteral("All documents are already enriched"));
        } else {
            enrich_btn_->setToolTip(
                QStringLiteral("Run online metadata + reference enrichment on %1 pending document(s)")
                    .arg(pending_enrich_count_));
        }
    }
    if (embed_btn_ != nullptr) {
        const bool enable = !embed_busy && pending_embed_count_ > 0 && has_embedding_key_;
        embed_btn_->setEnabled(enable);
        if (is_bg_running(BgTaskKind::Embed)) {
            embed_btn_->setToolTip(QStringLiteral("Embedding is currently running"));
        } else if (running_) {
            embed_btn_->setToolTip(QStringLiteral("Wait for the current import to finish"));
        } else if (!has_embedding_key_) {
            embed_btn_->setToolTip(
                QStringLiteral("No API key configured — add a Gemini or OpenRouter key in Settings"));
        } else if (pending_embed_count_ == 0) {
            embed_btn_->setToolTip(QStringLiteral("All documents are already embedded"));
        } else {
            embed_btn_->setToolTip(
                QStringLiteral("Generate embeddings for %1 unembedded document(s) (uses paid API)")
                    .arg(pending_embed_count_));
        }
    }
}

void ImportActivityWidget::set_drawer_visible(bool visible) {
    emit drawer_visibility_requested(visible);
}

void ImportActivityWidget::toggle_drawer() {
    const bool show = !isVisible();
    if (show) {
        refresh_action_states();
    }
    set_drawer_visible(show);
}

void ImportActivityWidget::clear_finished() {
    if (running_) {
        return;
    }
    rows_.clear();
    doc_id_to_key_.clear();
    map_updated_ = false;
    table_->setRowCount(0);
    update_summary_pill();
    set_drawer_visible(false);
}

}  // namespace mouse
