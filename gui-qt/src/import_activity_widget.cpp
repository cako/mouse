#include "import_activity_widget.hpp"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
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
        if (!running_) {
            inbox_debounce_timer_->start();
        }
    });
    connect(inbox_debounce_timer_, &QTimer::timeout, this, [this]() {
        if (!running_) {
            sync_inbox(/*quiet=*/true);
        }
    });
    reload_inbox_watcher();
    setVisible(false);
}

ImportActivityWidget::~ImportActivityWidget() {
    if (process_ != nullptr && process_->state() != QProcess::NotRunning) {
        process_->terminate();
        if (!process_->waitForFinished(1500)) {
            process_->kill();
            process_->waitForFinished(500);
        }
    }
}

void ImportActivityWidget::setup_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 6, 10, 6);
    root->setSpacing(6);

    auto* header = new QHBoxLayout();
    header->setSpacing(8);

    header_label_ = new QLabel(QStringLiteral("Import Activity"), this);
    QFont hf = header_label_->font();
    hf.setBold(true);
    header_label_->setFont(hf);

    enrich_btn_ = new QPushButton(QStringLiteral("Enrich Pending"), this);
    enrich_btn_->setToolTip(QStringLiteral("Run online metadata + reference enrichment on pending papers"));
    connect(enrich_btn_, &QPushButton::clicked, this, &ImportActivityWidget::enrich_pending);

    embed_btn_ = new QPushButton(QStringLiteral("Embed Pending"), this);
    embed_btn_->setToolTip(QStringLiteral("Generate embeddings for unembedded papers (uses paid API)"));
    connect(embed_btn_, &QPushButton::clicked, this, &ImportActivityWidget::embed_pending);

    clear_btn_ = new QPushButton(QStringLiteral("Clear"), this);
    close_btn_ = new QPushButton(QStringLiteral("Hide"), this);
    connect(clear_btn_, &QPushButton::clicked, this, &ImportActivityWidget::clear_finished);
    connect(close_btn_, &QPushButton::clicked, this, [this]() { setVisible(false); });

    header->addWidget(header_label_);
    header->addStretch(1);
    header->addWidget(enrich_btn_);
    header->addWidget(embed_btn_);
    header->addWidget(clear_btn_);
    header->addWidget(close_btn_);

    table_ = new QTableWidget(0, 3, this);
    table_->setHorizontalHeaderLabels(
        {QStringLiteral("Paper / File"), QStringLiteral("Stage"), QStringLiteral("Details")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->setMaximumHeight(180);

    root->addLayout(header);
    root->addWidget(table_);

    status_pill_ = new QToolButton();
    status_pill_->setAutoRaise(true);
    status_pill_->setVisible(false);
    status_pill_->setToolTip(QStringLiteral("Show or hide import activity"));
    connect(status_pill_, &QToolButton::clicked, this, &ImportActivityWidget::toggle_drawer);
}

QString ImportActivityWidget::resolve_mouse_cli() {
    const QString in_path = QStandardPaths::findExecutable(QStringLiteral("mouse"));
    if (!in_path.isEmpty()) {
        return in_path;
    }
    const QString app_dir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        app_dir + QStringLiteral("/mouse"),
        app_dir + QStringLiteral("/../target/release/mouse"),
        app_dir + QStringLiteral("/../target/debug/mouse"),
        app_dir + QStringLiteral("/../../target/release/mouse"),
        app_dir + QStringLiteral("/../../target/debug/mouse"),
    };
    for (const QString& c : candidates) {
        const QFileInfo fi(c);
        if (fi.exists() && fi.isExecutable()) {
            return fi.canonicalFilePath();
        }
    }
    return QStringLiteral("mouse");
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
        QStringLiteral("--progress-json"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    args.append(paths);
    start_cli(args,
              paths.size() == 1
                  ? QStringLiteral("Importing %1…").arg(QFileInfo(paths.front()).fileName())
                  : QStringLiteral("Importing %1 items…").arg(paths.size()));
}

void ImportActivityWidget::sync_inbox(bool quiet) {
    QStringList args = {
        QStringLiteral("watch"),
        QStringLiteral("--once"),
        QStringLiteral("--progress-json"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_cli(args, QStringLiteral("Scanning Inbox…"), quiet);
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

void ImportActivityWidget::enrich_pending() {
    QStringList args = {
        QStringLiteral("enrich"),
        QStringLiteral("--references"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_cli(args, QStringLiteral("Enriching pending papers…"), /*quiet=*/false);
}

void ImportActivityWidget::embed_pending() {
    QStringList args = {
        QStringLiteral("embed"),
    };
    if (!db_path_.empty()) {
        args << QStringLiteral("--db") << QString::fromStdString(db_path_.string());
    }
    start_cli(args, QStringLiteral("Embedding pending papers…"), /*quiet=*/false);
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
        process_->deleteLater();
        process_ = nullptr;
    }

    stdout_buffer_.clear();
    map_updated_ = false;
    running_ = true;
    quiet_run_ = quiet;
    if (enrich_btn_ != nullptr) enrich_btn_->setEnabled(false);
    if (embed_btn_ != nullptr) embed_btn_->setEnabled(false);

    const QString exe = resolve_mouse_cli();
    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::SeparateChannels);

    connect(process_, &QProcess::readyReadStandardOutput, this,
            &ImportActivityWidget::handle_stdout_chunk);
    connect(process_, &QProcess::finished, this,
            [this](int exit_code, QProcess::ExitStatus exit_status) {
                if (!stdout_buffer_.trimmed().isEmpty()) {
                    handle_json_line(stdout_buffer_);
                    stdout_buffer_.clear();
                }
                const bool was_quiet = quiet_run_;
                running_ = false;
                quiet_run_ = false;
                if (enrich_btn_ != nullptr) enrich_btn_->setEnabled(true);
                if (embed_btn_ != nullptr) embed_btn_->setEnabled(true);
                update_summary_pill();
                if (exit_status == QProcess::NormalExit && exit_code == 0) {
                    if (!was_quiet) {
                        emit status_message(QStringLiteral("Import finished."));
                    }
                } else if (!was_quiet) {
                    const QString err = QString::fromUtf8(process_->readAllStandardError()).trimmed();
                    emit status_message(err.isEmpty()
                                            ? QStringLiteral("Import exited with code %1.").arg(exit_code)
                                            : QStringLiteral("Import failed: %1").arg(err));
                }
                if (!was_quiet) {
                    emit library_changed();
                }
            });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        const bool was_quiet = quiet_run_;
        running_ = false;
        quiet_run_ = false;
        if (enrich_btn_ != nullptr) enrich_btn_->setEnabled(true);
        if (embed_btn_ != nullptr) embed_btn_->setEnabled(true);
        update_summary_pill();
        if (!was_quiet) {
            emit status_message(
                QStringLiteral("Could not start `mouse` CLI. Build or add it to PATH."));
        }
    });

    if (!quiet) {
        status_pill_->setVisible(true);
        status_pill_->setText(start_msg);
        setVisible(true);
        emit status_message(start_msg);
    }
    process_->start(exe, args);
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

    const QString key = !doc_id.isEmpty() ? doc_id : (!dest.isEmpty() ? dest : file);
    if (key.isEmpty()) {
        return;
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
        status_pill_->setVisible(true);
        setVisible(true);
    }
    upsert_row(key, stage, label, detail);
    update_summary_pill();

    if (stage == Stage::Added || stage == Stage::Enriched || stage == Stage::Embedded) {
        emit library_changed();
    }
}

void ImportActivityWidget::upsert_row(const QString& key,
                                      Stage stage,
                                      const QString& label,
                                      const QString& detail) {
    auto it = rows_.find(key);
    if (it == rows_.end()) {
        const int r = table_->rowCount();
        table_->insertRow(r);
        table_->setItem(r, 0, new QTableWidgetItem(label));
        table_->setItem(r, 1, new QTableWidgetItem(stage_label(stage)));
        table_->setItem(r, 2, new QTableWidgetItem(detail));
        rows_.insert(key, RowState{r, stage, label, detail});
        return;
    }

    it->stage = stage;
    it->label = label;
    it->detail = detail;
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

void ImportActivityWidget::update_summary_pill() {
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

    if (parts.isEmpty()) {
        status_pill_->setVisible(running_);
        status_pill_->setText(running_ ? QStringLiteral("Working…") : QString{});
        header_label_->setText(QStringLiteral("Import Activity"));
        return;
    }

    const QString summary = parts.join(QStringLiteral(" · "));
    status_pill_->setVisible(true);
    status_pill_->setText(running_ ? QStringLiteral("Importing: %1").arg(summary) : summary);
    header_label_->setText(QStringLiteral("Import Activity — %1").arg(summary));
}

void ImportActivityWidget::toggle_drawer() {
    setVisible(!isVisible());
}

void ImportActivityWidget::clear_finished() {
    if (running_) {
        return;
    }
    rows_.clear();
    map_updated_ = false;
    table_->setRowCount(0);
    update_summary_pill();
    setVisible(false);
}

}  // namespace mouse
