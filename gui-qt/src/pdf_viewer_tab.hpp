#pragma once

#include "settings.hpp"

#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <unordered_map>
#include <vector>

class QEvent;
class QFont;
class QImage;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QResizeEvent;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QTimer;
class QTreeView;

#ifdef MOUSE_HAS_QT_PDF
class QPdfBookmarkModel;
class QPdfDocument;
class QPdfSearchModel;
#endif

namespace mouse {

class PdfToneEffect;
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
                          QWidget* parent = nullptr);
    ~PdfViewerTab() override;

    [[nodiscard]] const QString& doc_id() const noexcept { return doc_id_; }
    [[nodiscard]] const QString& title() const noexcept { return title_; }
    [[nodiscard]] const QString& file_path() const noexcept { return file_path_; }
    [[nodiscard]] bool is_find_bar_visible() const noexcept;
    [[nodiscard]] bool is_outline_visible() const noexcept { return outline_visible_; }
    [[nodiscard]] bool has_text_selection() const noexcept;
    [[nodiscard]] QString selected_text() const;
    [[nodiscard]] PdfColorMode color_mode() const noexcept { return color_mode_; }
    [[nodiscard]] PdfReadingState reading_state() const noexcept;

    void zoom_in();
    void zoom_out();
    void reset_zoom();
    void fit_to_width();
    void fit_to_content();
    void open_find_bar();
    void close_find_bar();
    void find_and_jump(const QString& term);
    void clear_text_selection();
    void select_current_page_text();
    void set_color_mode(PdfColorMode mode);
    void set_outline_visible(bool visible);
    void toggle_outline();
    void apply_ui_font(const QFont& base_font);

signals:
    void open_external_requested(const QString& file_path);
    void search_in_library_requested(const QString& text);
    void status_message(const QString& msg);
    void reading_state_changed(const QString& doc_id, PdfReadingState state);
    void color_mode_changed(PdfColorMode mode);
    void outline_visibility_changed(bool visible);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    struct ContentBounds {
        double left_frac = 0.0;
        double right_frac = 1.0;
        bool valid = false;
    };

    void setup_toolbar(QWidget* parent_bar);
    void setup_find_bar(QWidget* parent_bar);
    void go_to_page(int one_based_page);
    void update_nav_state();
    void update_zoom_label();
    void update_tone_button();
    void apply_fit_content(bool user_initiated);
    void schedule_state_emit();
    void run_find();
    void find_next();
    void find_prev();
    void update_find_status();

    [[nodiscard]] static ContentBounds compute_content_bounds(const QImage& img);

    QString doc_id_;
    QString title_;
    QString resolved_path_;
    QString file_path_;

    QPushButton* outline_btn_ = nullptr;
    QPushButton* prev_btn_ = nullptr;
    QSpinBox* page_spin_ = nullptr;
    QLabel* page_total_label_ = nullptr;
    QPushButton* next_btn_ = nullptr;
    QPushButton* zoom_out_btn_ = nullptr;
    QLabel* zoom_label_ = nullptr;
    QPushButton* zoom_in_btn_ = nullptr;
    QPushButton* fit_width_btn_ = nullptr;
    QPushButton* fit_content_btn_ = nullptr;
    QPushButton* tone_btn_ = nullptr;
    QPushButton* find_btn_ = nullptr;
    QPushButton* open_external_btn_ = nullptr;

    QWidget* find_bar_ = nullptr;
    QLineEdit* find_edit_ = nullptr;
    QPushButton* find_prev_btn_ = nullptr;
    QPushButton* find_next_btn_ = nullptr;
    QLabel* find_status_label_ = nullptr;
    QPushButton* find_close_btn_ = nullptr;
    QTimer* find_timer_ = nullptr;
    QTimer* save_state_timer_ = nullptr;

    int page_count_ = 1;
    int current_page_ = 1;
    PdfZoomMode zoom_mode_ = PdfZoomMode::FitWidth;
    double zoom_factor_ = 1.0;
    double last_content_center_ = 0.5;
    PdfColorMode color_mode_ = PdfColorMode::Normal;
    bool outline_visible_ = false;
    bool doc_ready_ = false;
    PdfReadingState pending_initial_state_;
    QString pending_find_term_;
    QString pending_fallback_token_;

    PdfToneEffect* tone_effect_ = nullptr;

#ifdef MOUSE_HAS_QT_PDF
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
