#include "document_backend.hpp"

#include "djvu_document.hpp"
#include "mupdf_document.hpp"

#include <QColor>
#include <algorithm>

namespace mouse {

void apply_pdf_color_mode(QImage& img, PdfColorMode mode) {
    if (img.isNull() || mode == PdfColorMode::Normal) {
        return;
    }
    if (img.format() != QImage::Format_ARGB32 &&
        img.format() != QImage::Format_ARGB32_Premultiplied) {
        img = img.convertToFormat(QImage::Format_ARGB32);
    }
    const int w = img.width();
    const int h = img.height();

    if (mode == PdfColorMode::Sepia) {
        for (int y = 0; y < h; ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const QRgb px = line[x];
                const int a = qAlpha(px);
                const int r = (qRed(px) * 250) / 255;
                const int g = (qGreen(px) * 237) / 255;
                const int b = (qBlue(px) * 209) / 255;
                line[x] = qRgba(r, g, b, a);
            }
        }
    } else if (mode == PdfColorMode::Dark || mode == PdfColorMode::DarkSepia) {
        // Hue-preserving lightness inversion mapped into dark reading ranges.
        const bool warm = (mode == PdfColorMode::DarkSepia);
        const int base_r = warm ? 30 : 24;
        const int base_g = warm ? 26 : 24;
        const int base_b = warm ? 20 : 24;
        const int span_r = warm ? 200 : 208;
        const int span_g = warm ? 190 : 208;
        const int span_b = warm ? 168 : 208;
        for (int y = 0; y < h; ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const QRgb px = line[x];
                const int a = qAlpha(px);
                const int r = qRed(px);
                const int g = qGreen(px);
                const int b = qBlue(px);
                const int max_c = std::max({r, g, b});
                const int min_c = std::min({r, g, b});
                const int sum_mm = max_c + min_c;
                const int inv_r = std::clamp(255 - sum_mm + r, 0, 255);
                const int inv_g = std::clamp(255 - sum_mm + g, 0, 255);
                const int inv_b = std::clamp(255 - sum_mm + b, 0, 255);
                const int out_r = base_r + (inv_r * span_r) / 255;
                const int out_g = base_g + (inv_g * span_g) / 255;
                const int out_b = base_b + (inv_b * span_b) / 255;
                line[x] = qRgba(out_r, out_g, out_b, a);
            }
        }
    } else if (mode == PdfColorMode::DuotoneLight) {
        // Grayscale mapped to dark espresso ink (#3A2A1C) on warm parchment (#F5E8CC).
        for (int y = 0; y < h; ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const QRgb px = line[x];
                const int a = qAlpha(px);
                const int lum = (qRed(px) * 77 + qGreen(px) * 150 + qBlue(px) * 29) >> 8;
                const int out_r = 58 + (lum * 187) / 255;
                const int out_g = 42 + (lum * 190) / 255;
                const int out_b = 28 + (lum * 176) / 255;
                line[x] = qRgba(out_r, out_g, out_b, a);
            }
        }
    } else if (mode == PdfColorMode::DuotoneDark) {
        // Inverted grayscale mapped to cream ink (#EAD9B7) on dark walnut (#241C16).
        for (int y = 0; y < h; ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const QRgb px = line[x];
                const int a = qAlpha(px);
                const int lum = (qRed(px) * 77 + qGreen(px) * 150 + qBlue(px) * 29) >> 8;
                const int inv_lum = 255 - lum;
                const int out_r = 36 + (inv_lum * 198) / 255;
                const int out_g = 28 + (inv_lum * 189) / 255;
                const int out_b = 22 + (inv_lum * 161) / 255;
                line[x] = qRgba(out_r, out_g, out_b, a);
            }
        }
    }
}

bool is_djvu_file_path(const QString& file_path) {
    return file_path.endsWith(QStringLiteral(".djvu"), Qt::CaseInsensitive) ||
           file_path.endsWith(QStringLiteral(".djv"), Qt::CaseInsensitive);
}

std::shared_ptr<DocumentBackend> open_document_backend(const QString& file_path,
                                                       QString* error_out) {
    if (is_djvu_file_path(file_path)) {
#ifdef MOUSE_HAS_DJVU
        return DjvuDocument::open(file_path, error_out);
#else
        if (error_out != nullptr) {
            *error_out = QStringLiteral("DjVu support was not enabled in this build.");
        }
        return nullptr;
#endif
    }

#ifdef MOUSE_HAS_MUPDF
    return MuPdfDocument::open(file_path, error_out);
#else
    if (error_out != nullptr) {
        *error_out = QStringLiteral("PDF support (MuPDF) was not enabled in this build.");
    }
    return nullptr;
#endif
}

}  // namespace mouse

