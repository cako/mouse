#pragma once

#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <vector>

class QEvent;
class QFont;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QResizeEvent;
class QScrollArea;
class QSpinBox;
class QTimer;

#ifdef MOUSE_HAS_QT_PDF
class QPdfDocument;
class QPdfSearchModel;
class QPdfView;
#endif

namespace mouse {

/// In-app PDF reader tab (uses native Qt6::PdfWidgets when available, else async pdftoppm).
class PdfViewerTab final : public QWidget {
    Q_OBJECT

public:
    explicit PdfViewerTab(QString doc_id,
                          QString title,
                          QString file_path,
                          QWidget* parent = nullptr);
    ~PdfViewerTab() override;

    [[nodiscard]] const QString& doc_id() const noexcept { return doc_id_; }
    [[nodiscard]] const QString& file_path() const noexcept { return file_path_; }
    [[nodiscard]] bool is_find_bar_visible() const noexcept;

    void zoom_in();
    void zoom_out();
    void reset_zoom();
    void open_find_bar();
    void close_find_bar();
    void apply_ui_font(const QFont& base_font);

signals:
    void open_external_requested(const QString& file_path);
    void status_message(const QString& msg);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void setup_toolbar(QWidget* parent_bar);
    void setup_find_bar(QWidget* parent_bar);
    void go_to_page(int one_based_page);
    void update_nav_state();
    void update_zoom_label();
    void run_find();
    void find_next();
    void find_prev();
    void update_find_status();

    QString doc_id_;
    QString title_;
    QString resolved_path_;
    QString file_path_;

    QPushButton* prev_btn_ = nullptr;
    QSpinBox* page_spin_ = nullptr;
    QLabel* page_total_label_ = nullptr;
    QPushButton* next_btn_ = nullptr;
    QPushButton* zoom_out_btn_ = nullptr;
    QLabel* zoom_label_ = nullptr;
    QPushButton* zoom_in_btn_ = nullptr;
    QPushButton* fit_width_btn_ = nullptr;
    QPushButton* find_btn_ = nullptr;
    QPushButton* open_external_btn_ = nullptr;

    QWidget* find_bar_ = nullptr;
    QLineEdit* find_edit_ = nullptr;
    QPushButton* find_prev_btn_ = nullptr;
    QPushButton* find_next_btn_ = nullptr;
    QLabel* find_status_label_ = nullptr;
    QPushButton* find_close_btn_ = nullptr;
    QTimer* find_timer_ = nullptr;

    int page_count_ = 1;
    int current_page_ = 1;
    bool fit_width_ = true;
    double zoom_factor_ = 1.0;

#ifdef MOUSE_HAS_QT_PDF
    void jump_to_search_result(int idx);

    QPdfDocument* pdf_doc_ = nullptr;
    QPdfView* pdf_view_ = nullptr;
    QPdfSearchModel* search_model_ = nullptr;
    int search_result_idx_ = -1;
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
