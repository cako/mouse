#pragma once

#include <QFrame>
#include <QPixmap>
#include <QString>
#include <cstdint>
#include <vector>

#include "paper.hpp"

class QFont;
class QHBoxLayout;
class QScrollArea;
class QProcess;
class QTimer;

namespace mouse {

class ThumbnailCanvas;

/// Async, disk-cached page-1 PDF thumbnail preview anchored in the bottom-right pane.
class PdfThumbnailWidget final : public QFrame {
    Q_OBJECT

public:
    explicit PdfThumbnailWidget(QWidget* parent = nullptr);
    ~PdfThumbnailWidget() override;

    void set_paper(const QString& doc_id, const QString& file_path);
    void clear();
    void apply_font(const QFont& base_font);
    void set_live_resize_active(bool active);

    /// Shows a clickable thumbnail strip when the work has more than one PDF copy.
    void set_files(const QString& doc_id, const std::vector<PaperFile>& files);

signals:
    void file_activated(const QString& doc_id, const QString& path, const QString& role);

private slots:
    void start_pending_preview();

private:
    void cancel_render(bool deleting = false);
    void show_placeholder(const QString& text);

    ThumbnailCanvas* canvas_ = nullptr;
    QScrollArea* strip_scroll_ = nullptr;
    QHBoxLayout* strip_layout_ = nullptr;
    QTimer* debounce_timer_ = nullptr;
    QProcess* render_proc_ = nullptr;

    QString pending_doc_id_;
    QString pending_path_;
    QString active_doc_id_;
    QString in_flight_doc_id_;
    QString in_flight_cache_path_;
    std::uint64_t render_gen_ = 0;
};

}  // namespace mouse
