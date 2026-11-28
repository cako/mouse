#pragma once

#include <QFrame>
#include <QPixmap>
#include <QString>

class QFont;
class QLabel;
class QMouseEvent;
class QProcess;
class QResizeEvent;
class QTimer;

namespace mouse {

/// Async, disk-cached page-1 PDF thumbnail preview anchored in the bottom-right pane.
class PdfThumbnailWidget final : public QFrame {
    Q_OBJECT

public:
    explicit PdfThumbnailWidget(QWidget* parent = nullptr);
    ~PdfThumbnailWidget() override;

    void set_paper(const QString& doc_id, const QString& file_path);
    void clear();
    void apply_font(const QFont& base_font);

signals:
    void activated();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private slots:
    void start_pending_preview();

private:
    void cancel_render(bool deleting = false);
    void update_scaled_pixmap();
    void show_placeholder(const QString& text);

    QLabel* image_label_ = nullptr;
    QLabel* caption_label_ = nullptr;
    QTimer* debounce_timer_ = nullptr;
    QProcess* render_proc_ = nullptr;

    QString pending_doc_id_;
    QString pending_path_;
    QString active_doc_id_;
    QString in_flight_doc_id_;
    QString in_flight_cache_path_;
    QPixmap full_pixmap_;
    bool has_valid_pdf_ = false;
};

}  // namespace mouse
