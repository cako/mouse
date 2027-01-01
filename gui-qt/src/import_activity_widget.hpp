#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QToolButton>
#include <QWidget>
#include <array>
#include <filesystem>

class QFileSystemWatcher;
class QLabel;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QTimer;
struct sqlite3;

namespace mouse {

/// Compact status-bar pill + expandable drawer that runs `mouse import` / `mouse watch --once`
/// via QProcess and streams `--progress-json` events into the 4-stage model:
/// Queued -> Added -> Enriched -> Embedded (plus Duplicate / Needs Review).
class ImportActivityWidget final : public QWidget {
    Q_OBJECT

public:
    explicit ImportActivityWidget(std::filesystem::path db_path, QWidget* parent = nullptr);
    ~ImportActivityWidget() override;

    /// Returns the pill button suitable for adding as a permanent statusBar widget.
    [[nodiscard]] QToolButton* status_pill() const noexcept { return status_pill_; }

    /// Import explicit files or folders (copy by default).
    void import_paths(const QStringList& paths, bool move_files = false);

    /// Sweep the configured Inbox folder once (move + rename).
    /// When `quiet` is true, stays hidden unless an event is actually emitted.
    void sync_inbox(bool quiet = false);

    /// Start/restart the built-in QFileSystemWatcher on the configured `inbox_dir`.
    void reload_inbox_watcher();

    /// Resume pending enrichment (and embedding if `auto_embed` is enabled) when idle.
    void resume_pending_if_enabled();

    /// Add a metadata-only entry (no PDF required) by resolving a DOI or ISBN via `mouse lookup --add`.
    void add_by_identifier(const QString& query);

    /// Download arXiv PDF and LaTeX (.tex) source for an existing document via `mouse fetch-arxiv`.
    void fetch_arxiv_document(const QString& doc_id, bool force = false);

    /// Import metadata-only entries from a BibTeX (.bib) file via `mouse import-bibtex`.
    void import_bibtex(const QString& bib_path, bool groups_as_tags = false);

    /// Run `mouse enrich --references` in the background for pending documents (or all with `force`).
    void enrich_pending(bool force = false);

    /// Run `mouse enrich --references` in the background for a single document ID.
    void enrich_document(const QString& doc_id, bool force = true);

    /// Run `mouse embed` in the background for unembedded documents (or all with `force`).
    void embed_pending(bool force = false);

    /// Run `mouse embed` in the background for a single document ID.
    void embed_document(const QString& doc_id, bool force = false);

    /// Ensure the Import Activity drawer and its status-bar pill are visible.
    void show_drawer();

    /// Re-query DB pending counts and embedding API key availability to update button states.
    void refresh_action_states();

    /// Update `Enrich Pending` and `Embed Pending` enabled states from explicit counts.
    void set_action_states(int pending_enrich_count,
                           int pending_embed_count,
                           bool has_embedding_key);

    [[nodiscard]] int pending_enrich_count() const noexcept { return pending_enrich_count_; }
    [[nodiscard]] int pending_embed_count() const noexcept { return pending_embed_count_; }
    [[nodiscard]] bool has_embedding_key() const noexcept { return has_embedding_key_; }

signals:
    /// Emitted when papers have been added, enriched, embedded, or the map updated.
    void library_changed();
    /// Emitted with short human-readable status updates.
    void status_message(const QString& message);
    /// Emitted when the host dock/drawer should be shown or hidden.
    void drawer_visibility_requested(bool visible);
    /// Emitted when the user asks to reveal an imported document in the Library table.
    void reveal_document_requested(const QString& doc_id);

private:
    enum class Stage {
        Queued,
        Added,
        Enriched,
        Embedded,
        Duplicate,
        NeedsReview,
    };

    struct RowState {
        int row = -1;
        Stage stage = Stage::Queued;
        QString label;
        QString detail;
        QString source_file;
        QString doc_id;
    };

    enum class BgTaskKind {
        Enrich = 0,
        Embed = 1,
        Mathpix = 2,
    };

    struct BgTaskState {
        QPointer<QProcess> process;
        QString label;
        bool running = false;
    };

    void setup_ui();
    void start_cli(const QStringList& args, const QString& start_msg, bool quiet = false);
    void start_bg_cli(BgTaskKind kind,
                      const QStringList& args,
                      const QString& task_label,
                      const QString& start_msg);
    void finish_bg_cli(BgTaskKind kind);
    [[nodiscard]] bool is_bg_running(BgTaskKind kind) const noexcept;
    [[nodiscard]] bool any_bg_running() const noexcept;
    [[nodiscard]] QStringList active_bg_labels() const;
    void handle_stdout_chunk();
    void handle_json_line(const QByteArray& line);
    void upsert_row(const QString& key,
                    Stage stage,
                    const QString& label,
                    const QString& detail,
                    const QString& source_file = {},
                    const QString& doc_id = {});
    void show_table_context_menu(const QPoint& pos);
    void update_summary_pill();
    void update_activity_indicator();
    void update_action_buttons();
    void sync_row_stages_from_db(sqlite3* raw_db);
    void seed_pending_rows_from_db(sqlite3* raw_db, bool has_key);
    bool maybe_start_mathpix_catchup();
    void clean_inbox_duplicates();
    void set_drawer_visible(bool visible);
    void toggle_drawer();
    void clear_finished();
    [[nodiscard]] static QString stage_label(Stage stage);
    [[nodiscard]] static Stage parse_stage(const QString& raw);

    std::filesystem::path db_path_;
    QPointer<QToolButton> status_pill_;
    QLabel* header_label_ = nullptr;
    QProgressBar* activity_bar_ = nullptr;
    QLabel* stats_label_ = nullptr;
    QProgressBar* added_bar_ = nullptr;
    QProgressBar* enriched_bar_ = nullptr;
    QProgressBar* embedded_bar_ = nullptr;
    QPushButton* enrich_btn_ = nullptr;
    QPushButton* embed_btn_ = nullptr;
    QPushButton* clean_dups_btn_ = nullptr;
    QPushButton* clear_btn_ = nullptr;
    QPushButton* close_btn_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPointer<QProcess> process_;
    std::array<BgTaskState, 3> bg_tasks_;
    QFileSystemWatcher* inbox_watcher_ = nullptr;
    QTimer* inbox_debounce_timer_ = nullptr;
    QTimer* stats_tick_timer_ = nullptr;
    QTimer* bg_poll_timer_ = nullptr;
    QElapsedTimer run_timer_;
    QString watched_inbox_dir_;
    QByteArray stdout_buffer_;
    QHash<QString, RowState> rows_;
    QHash<QString, QString> doc_id_to_key_;
    bool running_ = false;
    bool pending_inbox_sync_ = false;
    bool kick_bg_after_import_ = false;
    bool pending_bg_embed_ = false;
    bool auto_enrich_ = true;
    bool auto_embed_ = false;
    bool quiet_run_ = false;
    bool map_updated_ = false;
    int pending_enrich_count_ = 0;
    int pending_embed_count_ = 0;
    bool has_embedding_key_ = false;
    bool mathpix_catchup_attempted_ = false;
};

}  // namespace mouse
