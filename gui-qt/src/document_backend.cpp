#include "document_backend.hpp"

#include "djvu_document.hpp"
#include "mupdf_document.hpp"

#include <QColor>
#include <QStringView>
#include <algorithm>
#include <array>

namespace mouse {

namespace {

bool is_sentence_closing_char(QChar ch) {
    return ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QChar(0x201D) ||
           ch == QChar(0x2019) || ch == QLatin1Char(')') || ch == QLatin1Char(']');
}

bool is_common_abbreviation(const QString& text, int dot_idx) {
    int word_start = dot_idx;
    while (word_start > 0 && text[word_start - 1].isLetter()) {
        --word_start;
    }
    const int word_len = dot_idx - word_start;
    if (word_len <= 0) {
        return false;
    }

    // Single uppercase initial (e.g., "J. Smith", "A. B. Jones").
    if (word_len == 1 && text[word_start].isUpper()) {
        if (word_start == 0 || text[word_start - 1].isSpace() ||
            text[word_start - 1] == QLatin1Char('(') ||
            text[word_start - 1] == QLatin1Char('[') ||
            text[word_start - 1] == QLatin1Char('"') ||
            text[word_start - 1] == QLatin1Char('\'')) {
            return true;
        }
    }

    // Dotted abbreviations like "e.g." or "i.e." where the previous letter is preceded by '.'.
    if (word_len == 1 && word_start >= 2 && text[word_start - 1] == QLatin1Char('.') &&
        text[word_start - 2].isLetter()) {
        return true;
    }

    const QString word = text.mid(word_start, word_len).toLower();
    static constexpr std::array<QLatin1StringView, 24> kAbbrevs = {
        QLatin1StringView("al"),     QLatin1StringView("approx"), QLatin1StringView("cf"),
        QLatin1StringView("ch"),     QLatin1StringView("dr"),     QLatin1StringView("eq"),
        QLatin1StringView("eqs"),    QLatin1StringView("etc"),    QLatin1StringView("fig"),
        QLatin1StringView("figs"),   QLatin1StringView("inc"),    QLatin1StringView("jr"),
        QLatin1StringView("ltd"),    QLatin1StringView("mr"),     QLatin1StringView("mrs"),
        QLatin1StringView("ms"),     QLatin1StringView("no"),     QLatin1StringView("pp"),
        QLatin1StringView("prof"),   QLatin1StringView("ref"),    QLatin1StringView("refs"),
        QLatin1StringView("sec"),    QLatin1StringView("sr"),     QLatin1StringView("vs"),
    };
    for (QLatin1StringView abbr : kAbbrevs) {
        if (word == abbr) {
            return true;
        }
    }
    if (word == QLatin1StringView("tab") || word == QLatin1StringView("vol") ||
        word == QLatin1StringView("st") || word == QLatin1StringView("p")) {
        return true;
    }
    return false;
}

/// If `punct_idx` terminates a sentence, returns the exclusive end index (including any
/// immediately following closing quotes/brackets); otherwise returns -1.
int sentence_terminator_end(const QString& text, int punct_idx) {
    const int n = static_cast<int>(text.size());
    if (punct_idx < 0 || punct_idx >= n) {
        return -1;
    }
    const QChar c = text[punct_idx];
    if (c != QLatin1Char('.') && c != QLatin1Char('!') && c != QLatin1Char('?')) {
        return -1;
    }

    // Ellipsis ("..." or multi-dot) only terminates on the final dot.
    if (c == QLatin1Char('.') && punct_idx + 1 < n && text[punct_idx + 1] == QLatin1Char('.')) {
        return -1;
    }

    if (c == QLatin1Char('.') && is_common_abbreviation(text, punct_idx)) {
        return -1;
    }

    int end = punct_idx + 1;
    while (end < n && is_sentence_closing_char(text[end])) {
        ++end;
    }
    if (end < n && !text[end].isSpace()) {
        return -1;
    }
    return end;
}

}  // namespace

std::pair<int, int> find_sentence_bounds(const QString& text, int anchor_idx) {
    const int n = static_cast<int>(text.size());
    if (n == 0) {
        return {0, 0};
    }

    int pos = std::clamp(anchor_idx, 0, n - 1);
    // If clicking directly on whitespace, snap to nearest non-space char on the same side.
    if (text[pos].isSpace()) {
        int r = pos;
        while (r < n && text[r].isSpace()) {
            ++r;
        }
        int l = pos;
        while (l >= 0 && text[l].isSpace()) {
            --l;
        }
        if (l >= 0 && (r >= n || (pos - l) <= (r - pos))) {
            pos = l;
        } else if (r < n) {
            pos = r;
        } else {
            return {0, 0};
        }
    }

    int start = 0;
    for (int i = pos - 1; i >= 0; --i) {
        const int term_end = sentence_terminator_end(text, i);
        if (term_end >= 0 && term_end <= pos) {
            start = term_end;
            break;
        }
    }
    while (start < n && text[start].isSpace()) {
        ++start;
    }

    int end = n;
    for (int i = start; i < n; ++i) {
        const int term_end = sentence_terminator_end(text, i);
        if (term_end >= 0 && i >= pos) {
            end = term_end;
            break;
        }
        if (term_end >= 0 && term_end > pos) {
            end = term_end;
            break;
        }
    }
    while (end > start && text[end - 1].isSpace()) {
        --end;
    }

    if (end <= start) {
        return {0, 0};
    }
    return {start, end};
}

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

