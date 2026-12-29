#pragma once

#include "settings.hpp"

#include <QPixmap>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
#include "document_backend.hpp"
#endif

class QAction;
class QEvent;
class QFileSystemWatcher;
class QFont;
class QImage;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QStandardItemModel;
class QTimer;
class QToolButton;
class QTreeView;

#ifdef MOUSE_HAS_QT_PDF
class QPdfBookmarkModel;
class QPdfDocument;
class QPdfSearchModel;
#endif

namespace mouse {

class MuPdfView;
class PdfToneEffect;
struct PreviewLibraryPaper;
class SelectablePdfView;

/// In-app PDF reader tab (uses native Qt6::PdfWidgets when available, else async pdftoppm).
class PdfViewerTab final : public QWidget {
    Q_OBJECT

public:
    explicit PdfViewerTab(QString doc_id,
                          QString title,
                          QString file_path,
                          PdfReadingState initial_state = {},
                          PdfColorMode initial_color_mode = PdfColorMode::Normal,
                          bool initial_outline_visible = false,
                          bool auto_detect_columns = false,
                          QWidget* parent = nullptr);
    ~PdfViewerTab() override;

    [[nodiscard]] const QString& doc_id() const noexcept { return doc_id_; }
    [[nodiscard]] const QString& title() const noexcept { return title_; }
    [[nodiscard]] const QString& file_path() const noexcept { return file_path_; }
    [[nodiscard]] bool is_document_ready() const noexcept { return doc_ready_; }
    [[nodiscard]] bool auto_reload() const noexcept { return auto_reload_enabled_; }
    [[nodiscard]] bool is_find_bar_visible() const noexcept;
    [[nodiscard]] bool is_outline_visible() const noexcept { return outline_visible_; }
    [[nodiscard]] bool has_text_selection() const noexcept;
    [[nodiscard]] QString selected_text() const;
    [[nodiscard]] PdfColorMode color_mode() const noexcept { return color_mode_; }
    [[nodiscard]] PdfReadingState reading_state() const noexcept;

    struct ContentBounds {
        double left_frac = 0.0;
        double right_frac = 1.0;
        bool valid = false;
    };

    struct ContentFitTarget {
        double zoom = 1.0;
        double center_frac = 0.5;
        bool valid = false;
    };

    [[nodiscard]] static QString standalone_doc_id(const QString& file_path);
    [[nodiscard]] static bool is_standalone_doc_id(const QString& doc_id);

    [[nodiscard]] static ContentBounds compute_content_bounds(const QImage& img);
    [[nodiscard]] static ContentFitTarget interpolate_content_fit(
        const ContentFitTarget& a,
        const ContentFitTarget& b,
        double linear_t);
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    [[nodiscard]] static ContentBounds compute_structured_content_bounds(
        const std::vector<PageHorizontalBox>& primary,
        const std::vector<std::vector<PageHorizontalBox>>& neighbors);
    [[nodiscard]] static int select_best_search_hit(const std::vector<PdfSearchHit>& hits,
                                                    int target_occurrence,
                                                    const QString& context_hint);
#endif

    void zoom_in();
    void zoom_out();
    void reset_zoom();
    void set_custom_zoom(double factor);
    void fit_to_width();
    void toggle_fit_width();
    void set_content_centering(bool enabled);
    void toggle_content_centering();
    [[nodiscard]] bool content_centering() const noexcept { return content_centering_; }
    void set_column_mode(bool enabled);
    void toggle_column_mode();
    [[nodiscard]] bool column_mode() const noexcept { return column_mode_; }
    void fit_to_content();
    void open_find_bar();
    void close_find_bar();
    void find_and_jump(const QString& term,
                       int target_occurrence = 0,
                       const QString& context_hint = {});
    void clear_text_selection();
    void select_current_page_text();
    void set_color_mode(PdfColorMode mode);
    void set_outline_visible(bool visible);
    void toggle_outline();
    void reload_document(bool manual = true);
    void set_auto_reload(bool enabled);
    void update_file_path(const QString& new_file_path, const QString& new_title = {});
    void apply_ui_font(const QFont& base_font);
    void set_references(std::vector<PaperReference> refs);
    void set_library_papers(std::vector<PreviewLibraryPaper> papers);
    void set_doi_resolver(const QString& resolver);

signals:
    void open_external_requested(const QString& file_path);
    void search_in_library_requested(const QString& text);
    void open_paper_in_background_requested(const QString& doc_id);
    void status_message(const QString& msg);
    void reading_state_changed(const QString& doc_id, PdfReadingState state);
    void zoom_state_changed(PdfZoomMode mode, double zoom_factor);
    void content_centering_changed(bool enabled);
    void color_mode_changed(PdfColorMode mode);
    void outline_visibility_changed(bool visible);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void setup_toolbar(QWidget* parent_bar);
    void setup_find_bar(QWidget* parent_bar);
    void refresh_icons();
    void go_to_page(int one_based_page);
    void update_nav_state();
    void update_zoom_label();
    void commit_zoom_edit();
    [[nodiscard]] double displayed_zoom_factor() const;
    void update_tone_button();
    void apply_content_centering(bool user_initiated);
    void schedule_state_emit();
    void run_find();
    void find_next();
    void find_prev();
    void update_find_status();
    void rearm_file_watcher();
    void record_file_signature();
    [[nodiscard]] bool file_signature_changed() const;
    void on_watched_path_changed(const QString& path, bool from_directory);
    void start_reload(bool manual);

    QString doc_id_;
    QString title_;
    QString resolved_path_;
    QString file_path_;

    QToolButton* outline_btn_ = nullptr;
    QToolButton* prev_btn_ = nullptr;
    QSpinBox* page_spin_ = nullptr;
    QLabel* page_total_label_ = nullptr;
    QToolButton* next_btn_ = nullptr;
    QToolButton* zoom_out_btn_ = nullptr;
    QLineEdit* zoom_edit_ = nullptr;
    QToolButton* zoom_in_btn_ = nullptr;
    QToolButton* fit_width_btn_ = nullptr;
    QToolButton* fit_content_btn_ = nullptr;
    QToolButton* columns_btn_ = nullptr;
    QToolButton* tone_btn_ = nullptr;
    QToolButton* find_btn_ = nullptr;
    QToolButton* watch_btn_ = nullptr;
    QToolButton* reload_btn_ = nullptr;
    QToolButton* open_external_btn_ = nullptr;
    QScrollArea* toolbar_scroll_ = nullptr;
    QWidget* toolbar_ = nullptr;

    QWidget* find_bar_ = nullptr;
    QLineEdit* find_edit_ = nullptr;
    QAction* find_icon_action_ = nullptr;
    QPushButton* find_prev_btn_ = nullptr;
    QPushButton* find_next_btn_ = nullptr;
    QLabel* find_status_label_ = nullptr;
    QPushButton* find_close_btn_ = nullptr;
    QTimer* find_timer_ = nullptr;
    QTimer* save_state_timer_ = nullptr;
    QFileSystemWatcher* file_watcher_ = nullptr;
    QTimer* reload_debounce_timer_ = nullptr;
    bool auto_reload_enabled_ = false;
    bool reload_manual_pending_ = false;
    bool reload_in_flight_ = false;
    int reload_retry_count_ = 0;
    qint64 last_file_size_ = -1;
    qint64 last_file_mtime_ms_ = -1;

    int page_count_ = 1;
    int current_page_ = 1;
    PdfZoomMode zoom_mode_ = PdfZoomMode::FitWidth;
    double zoom_factor_ = 1.0;
    bool content_centering_ = true;
    bool column_mode_ = false;
    bool auto_detect_columns_ = false;
    bool user_toggled_columns_ = false;
    double last_content_center_ = 0.5;
    PdfColorMode color_mode_ = PdfColorMode::Normal;
    bool outline_visible_ = false;
    bool doc_ready_ = false;
    bool applying_fit_content_ = false;
    PdfReadingState pending_initial_state_;
    QString pending_find_term_;
    int pending_target_occurrence_ = 0;
    QString pending_context_hint_;
    QString pending_fallback_token_;

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    [[nodiscard]] ContentBounds cached_page_bounds(int zero_page) const;
    [[nodiscard]] ContentBounds effective_cached_content_bounds(int zero_page, bool* needs_probe) const;
    [[nodiscard]] ContentFitTarget compute_page_fit_target(int zero_page, bool* needs_probe) const;
    void request_content_bounds_probe(int page_a, int page_b);
    void dispatch_next_content_bounds_probe();
    void update_content_centering_on_scroll();
    void populate_outline();
    void jump_to_search_result(int idx);
    void apply_anchored_zoom(double multiplier, QPointF anchor);

    QSplitter* reader_splitter_ = nullptr;
    QWidget* outline_panel_ = nullptr;
    QTreeView* outline_view_ = nullptr;
    QLabel* outline_empty_label_ = nullptr;
    QStandardItemModel* outline_model_ = nullptr;
    std::shared_ptr<DocumentBackend> mupdf_doc_;
    MuPdfView* mupdf_view_ = nullptr;
    std::vector<PdfSearchHit> search_hits_;
    int search_result_idx_ = -1;
    std::shared_ptr<std::atomic<uint64_t>> search_generation_;
    QString last_completed_query_;
    bool search_in_flight_ = false;
    std::shared_ptr<std::atomic<uint64_t>> bounds_probe_generation_;
    std::shared_ptr<std::atomic<uint64_t>> reload_generation_;
    bool bounds_probe_in_flight_ = false;
    int pending_probe_page_a_ = -1;
    int pending_probe_page_b_ = -1;
    std::unordered_map<int, ContentBounds> content_bounds_cache_;
#elif defined(MOUSE_HAS_QT_PDF)
    PdfToneEffect* tone_effect_ = nullptr;
    [[nodiscard]] double effective_fit_width_zoom() const;
    [[nodiscard]] ContentBounds probe_page_bounds(int zero_page);
    [[nodiscard]] ContentBounds effective_content_bounds(int zero_page);
    void update_outline_state();
    void jump_to_search_result(int idx);

    QSplitter* reader_splitter_ = nullptr;
    QWidget* outline_panel_ = nullptr;
    QTreeView* outline_view_ = nullptr;
    QLabel* outline_empty_label_ = nullptr;
    QPdfBookmarkModel* bookmark_model_ = nullptr;
    QPdfDocument* pdf_doc_ = nullptr;
    SelectablePdfView* pdf_view_ = nullptr;
    QPdfSearchModel* search_model_ = nullptr;
    int search_result_idx_ = -1;
    std::unordered_map<int, ContentBounds> content_bounds_cache_;
#else
    PdfToneEffect* tone_effect_ = nullptr;
    void probe_page_count();
    void render_current_page();
    void update_fallback_pixmap();
    void extract_text_pages();
    void cancel_processes(bool deleting);

    QScrollArea* scroll_area_ = nullptr;
    QLabel* page_label_ = nullptr;
    QProcess* info_proc_ = nullptr;
    QProcess* render_proc_ = nullptr;
    QProcess* text_proc_ = nullptr;
    QPixmap full_pixmap_;
    bool text_extracted_ = false;
    bool text_extracting_ = false;
    QStringList page_texts_;
    std::vector<int> matching_pages_;
    int match_page_idx_ = -1;
#endif
};

}  // namespace mouse
