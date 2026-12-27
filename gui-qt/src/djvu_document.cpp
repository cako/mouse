#include "djvu_document.hpp"

#ifdef MOUSE_HAS_DJVU

#include <QByteArray>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>

namespace mouse {

namespace {

constexpr int kMaxSelectionQuads = 4096;
constexpr int kMaxSearchHitsPerPage = 512;

struct DdjvuPageDeleter {
    void operator()(ddjvu_page_t* p) const noexcept {
        if (p != nullptr) {
            ddjvu_page_release(p);
        }
    }
};
using DdjvuPagePtr = std::unique_ptr<ddjvu_page_t, DdjvuPageDeleter>;

struct DdjvuFormatDeleter {
    void operator()(ddjvu_format_t* f) const noexcept {
        if (f != nullptr) {
            ddjvu_format_release(f);
        }
    }
};
using DdjvuFormatPtr = std::unique_ptr<ddjvu_format_t, DdjvuFormatDeleter>;

struct DdjvuMiniexpGuard {
    ddjvu_document_t* doc = nullptr;
    miniexp_t expr = miniexp_nil;
    DdjvuMiniexpGuard(ddjvu_document_t* d, miniexp_t e) noexcept : doc(d), expr(e) {}
    ~DdjvuMiniexpGuard() {
        if (doc != nullptr && expr != miniexp_nil && expr != miniexp_dummy) {
            ddjvu_miniexp_release(doc, expr);
        }
    }
    DdjvuMiniexpGuard(const DdjvuMiniexpGuard&) = delete;
    DdjvuMiniexpGuard& operator=(const DdjvuMiniexpGuard&) = delete;
};

QString extract_context_snippet(const QString& full_text, int match_pos, int match_len) {
    constexpr int kRadius = 60;
    const int n = static_cast<int>(full_text.size());
    int start = std::max(0, match_pos - kRadius);
    int end = std::min(n, match_pos + match_len + kRadius);
    if (start > 0) {
        const int sp = full_text.indexOf(QLatin1Char(' '), start);
        if (sp > start && sp < match_pos) {
            start = sp + 1;
        }
    }
    if (end < n) {
        const int sp = full_text.lastIndexOf(QLatin1Char(' '), end);
        if (sp > match_pos + match_len && sp < end) {
            end = sp;
        }
    }
    QString snippet = full_text.mid(start, end - start).simplified();
    if (start > 0) {
        snippet.prepend(QStringLiteral("..."));
    }
    if (end < n) {
        snippet.append(QStringLiteral("..."));
    }
    return snippet;
}

bool expr_is_symbol(miniexp_t expr, const char* name) {
    if (!miniexp_symbolp(expr)) {
        return false;
    }
    const char* sym = miniexp_to_name(expr);
    return sym != nullptr && std::strcmp(sym, name) == 0;
}

std::vector<PdfOutlineNode> parse_outline_list(miniexp_t list) {
    std::vector<PdfOutlineNode> nodes;
    for (miniexp_t cur = list; miniexp_consp(cur); cur = miniexp_cdr(cur)) {
        miniexp_t item = miniexp_car(cur);
        if (!miniexp_consp(item)) {
            continue;
        }
        miniexp_t title_expr = miniexp_car(item);
        miniexp_t rest = miniexp_cdr(item);
        if (!miniexp_stringp(title_expr) || !miniexp_consp(rest)) {
            continue;
        }
        miniexp_t dest_expr = miniexp_car(rest);
        miniexp_t children_expr = miniexp_cdr(rest);

        PdfOutlineNode node;
        node.title = QString::fromUtf8(miniexp_to_str(title_expr)).simplified();
        if (miniexp_stringp(dest_expr)) {
            const QString dest = QString::fromUtf8(miniexp_to_str(dest_expr)).trimmed();
            if (dest.startsWith(QLatin1Char('#'))) {
                bool ok = false;
                const int one_based = dest.mid(1).toInt(&ok);
                if (ok && one_based >= 1) {
                    node.page = one_based - 1;
                }
            } else if (dest.contains(QStringLiteral("://"))) {
                node.uri = dest;
            }
        }
        if (miniexp_consp(children_expr)) {
            node.children = parse_outline_list(children_expr);
        }
        if (!node.title.isEmpty() || !node.children.empty()) {
            nodes.push_back(std::move(node));
        }
    }
    return nodes;
}

template <typename WordList>
void collect_pagetext_words(miniexp_t expr,
                            int img_height,
                            double scale_x,
                            double scale_y,
                            bool is_line_end,
                            WordList& out_words) {
    if (!miniexp_consp(expr)) {
        return;
    }

    miniexp_t head = miniexp_car(expr);
    miniexp_t rest = miniexp_cdr(expr);

    // Expected node layout: (type xmin ymin xmax ymax child_or_string ...)
    if (miniexp_symbolp(head) && miniexp_consp(rest)) {
        miniexp_t e_xmin = miniexp_car(rest);
        miniexp_t r1 = miniexp_cdr(rest);
        miniexp_t e_ymin = miniexp_consp(r1) ? miniexp_car(r1) : miniexp_nil;
        miniexp_t r2 = miniexp_consp(r1) ? miniexp_cdr(r1) : miniexp_nil;
        miniexp_t e_xmax = miniexp_consp(r2) ? miniexp_car(r2) : miniexp_nil;
        miniexp_t r3 = miniexp_consp(r2) ? miniexp_cdr(r2) : miniexp_nil;
        miniexp_t e_ymax = miniexp_consp(r3) ? miniexp_car(r3) : miniexp_nil;
        miniexp_t children = miniexp_consp(r3) ? miniexp_cdr(r3) : miniexp_nil;

        if (miniexp_numberp(e_xmin) && miniexp_numberp(e_ymin) && miniexp_numberp(e_xmax) &&
            miniexp_numberp(e_ymax)) {
            const int xmin = miniexp_to_int(e_xmin);
            const int ymin = miniexp_to_int(e_ymin);
            const int xmax = miniexp_to_int(e_xmax);
            const int ymax = miniexp_to_int(e_ymax);

            // If this node directly wraps a single string, emit it as a word.
            if (miniexp_consp(children) && miniexp_stringp(miniexp_car(children)) &&
                !miniexp_consp(miniexp_cdr(children))) {
                const QString text =
                    QString::fromUtf8(miniexp_to_str(miniexp_car(children))).trimmed();
                if (!text.isEmpty() && xmax >= xmin && ymax >= ymin) {
                    const double x0 = static_cast<double>(xmin) * scale_x;
                    const double x1 = static_cast<double>(xmax) * scale_x;
                    const double y0 = static_cast<double>(img_height - ymax) * scale_y;
                    const double y1 = static_cast<double>(img_height - ymin) * scale_y;
                    out_words.push_back({QRectF(QPointF(x0, y0), QPointF(x1, y1)), text, is_line_end});
                }
                return;
            }

            // Otherwise, recurse into child nodes. If this node is a line/para, mark the last word.
            const bool line_container =
                expr_is_symbol(head, "line") || expr_is_symbol(head, "para");
            const std::size_t before = out_words.size();
            for (miniexp_t c = children; miniexp_consp(c); c = miniexp_cdr(c)) {
                const bool last_child = !miniexp_consp(miniexp_cdr(c));
                collect_pagetext_words(miniexp_car(c), img_height, scale_x, scale_y,
                                       is_line_end && last_child, out_words);
            }
            if (line_container && out_words.size() > before) {
                out_words.back().ends_line = true;
            }
            return;
        }
    }

    for (miniexp_t c = expr; miniexp_consp(c); c = miniexp_cdr(c)) {
        collect_pagetext_words(miniexp_car(c), img_height, scale_x, scale_y, is_line_end,
                               out_words);
    }
}

double point_to_rect_distance_sq(const QRectF& r, QPointF pt) {
    const double dx = pt.x() < r.left() ? (r.left() - pt.x())
                                        : (pt.x() > r.right() ? (pt.x() - r.right()) : 0.0);
    const double dy = pt.y() < r.top() ? (r.top() - pt.y())
                                       : (pt.y() > r.bottom() ? (pt.y() - r.bottom()) : 0.0);
    return dx * dx + dy * dy;
}

}  // namespace

DjvuDocument::~DjvuDocument() {
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    if (doc_ != nullptr) {
        ddjvu_document_release(doc_);
        doc_ = nullptr;
    }
    if (ctx_ != nullptr) {
        ddjvu_context_release(ctx_);
        ctx_ = nullptr;
    }
}

void DjvuDocument::pump_messages_locked(bool wait, QString* last_error) const {
    if (ctx_ == nullptr) {
        return;
    }
    if (wait) {
        ddjvu_message_wait(ctx_);
    }
    while (const ddjvu_message_t* msg = ddjvu_message_peek(ctx_)) {
        if (msg->m_any.tag == DDJVU_ERROR && last_error != nullptr && msg->m_error.message != nullptr) {
            *last_error = QString::fromUtf8(msg->m_error.message);
        }
        ddjvu_message_pop(ctx_);
    }
}

std::shared_ptr<DjvuDocument> DjvuDocument::open(const QString& file_path, QString* error_out) {
    if (file_path.isEmpty()) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("Empty DjVu file path");
        }
        return nullptr;
    }

    auto instance = std::shared_ptr<DjvuDocument>(new DjvuDocument());
    instance->ctx_ = ddjvu_context_create("mouse-qt");
    if (instance->ctx_ == nullptr) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("Failed to create DjVuLibre context");
        }
        return nullptr;
    }

    const QByteArray utf8_path = file_path.toUtf8();
    instance->doc_ = ddjvu_document_create_by_filename_utf8(instance->ctx_, utf8_path.constData(), TRUE);
    if (instance->doc_ == nullptr) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("Failed to open DjVu file");
        }
        return nullptr;
    }

    QString last_err;
    while (!ddjvu_document_decoding_done(instance->doc_)) {
        instance->pump_messages_locked(true, &last_err);
        if (ddjvu_document_decoding_error(instance->doc_)) {
            if (error_out != nullptr) {
                *error_out = last_err.isEmpty() ? QStringLiteral("Failed to decode DjVu document")
                                              : last_err;
            }
            return nullptr;
        }
    }

    const int pages = ddjvu_document_get_pagenum(instance->doc_);
    if (pages <= 0) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("DjVu document has no pages");
        }
        return nullptr;
    }

    instance->page_count_ = pages;
    instance->page_metrics_.resize(static_cast<std::size_t>(pages));
    instance->words_loaded_.assign(static_cast<std::size_t>(pages), false);
    instance->words_cache_.resize(static_cast<std::size_t>(pages));
    return instance;
}

DjvuDocument::PageMetrics DjvuDocument::ensure_page_metrics_locked(int page) const {
    if (page < 0 || page >= page_count_ || doc_ == nullptr) {
        return {};
    }
    PageMetrics& cached = page_metrics_[static_cast<std::size_t>(page)];
    if (cached.loaded) {
        return cached;
    }

    ddjvu_pageinfo_t info{};
    ddjvu_status_t status = DDJVU_JOB_NOTSTARTED;
    while ((status = ddjvu_document_get_pageinfo(doc_, page, &info)) < DDJVU_JOB_OK) {
        pump_messages_locked(true);
    }

    cached.loaded = true;
    if (status == DDJVU_JOB_OK && info.width > 0 && info.height > 0) {
        cached.width_px = info.width;
        cached.height_px = info.height;
        cached.dpi = info.dpi > 0 ? info.dpi : 300;
        const double pt_w = static_cast<double>(info.width) * 72.0 / static_cast<double>(cached.dpi);
        const double pt_h = static_cast<double>(info.height) * 72.0 / static_cast<double>(cached.dpi);
        cached.point_size = QSizeF(std::max(1.0, pt_w), std::max(1.0, pt_h));
    }
    return cached;
}

QSizeF DjvuDocument::page_point_size(int page) const {
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    return ensure_page_metrics_locked(page).point_size;
}

std::vector<PdfOutlineNode> DjvuDocument::load_outline() const {
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    if (doc_ == nullptr) {
        return {};
    }

    miniexp_t outline = miniexp_dummy;
    while ((outline = ddjvu_document_get_outline(doc_)) == miniexp_dummy) {
        pump_messages_locked(true);
    }
    DdjvuMiniexpGuard outline_guard(doc_, outline);
    if (outline == miniexp_nil || !miniexp_consp(outline)) {
        return {};
    }

    miniexp_t list = expr_is_symbol(miniexp_car(outline), "bookmarks") ? miniexp_cdr(outline)
                                                                     : outline;
    return parse_outline_list(list);
}

std::vector<PdfPageLink> DjvuDocument::page_links(int /*page*/) const {
    return {};
}

QImage DjvuDocument::render_page(int page,
                                 QSize target_px,
                                 PdfColorMode color_mode,
                                 std::atomic<bool>* abort_flag) const {
    if (page < 0 || page >= page_count_ || target_px.width() <= 0 || target_px.height() <= 0) {
        return {};
    }
    if (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed)) {
        return {};
    }

    QImage img;
    {
        std::lock_guard<std::mutex> lock(djvu_mutex_);
        if (doc_ == nullptr ||
            (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed))) {
            return {};
        }

        DdjvuPagePtr dpage(ddjvu_page_create_by_pageno(doc_, page));
        if (!dpage) {
            return {};
        }

        while (!ddjvu_page_decoding_done(dpage.get())) {
            if (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed)) {
                return {};
            }
            pump_messages_locked(true);
            if (ddjvu_page_decoding_error(dpage.get())) {
                return {};
            }
        }

        if (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed)) {
            return {};
        }

        DdjvuFormatPtr fmt(ddjvu_format_create(DDJVU_FORMAT_RGB24, 0, nullptr));
        if (!fmt) {
            return {};
        }
        ddjvu_format_set_row_order(fmt.get(), 1);
        ddjvu_format_set_y_direction(fmt.get(), 1);

        QImage rgb(target_px, QImage::Format_RGB888);
        if (!rgb.isNull()) {
            rgb.fill(Qt::white);
            ddjvu_rect_t prect{0, 0, static_cast<unsigned int>(target_px.width()),
                               static_cast<unsigned int>(target_px.height())};
            ddjvu_rect_t rrect = prect;
            ddjvu_page_render(dpage.get(), DDJVU_RENDER_COLOR, &prect, &rrect, fmt.get(),
                              static_cast<unsigned long>(rgb.bytesPerLine()),
                              reinterpret_cast<char*>(rgb.bits()));
            img = rgb.convertToFormat(QImage::Format_ARGB32);
        }
    }

    if (img.isNull() || (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed))) {
        return {};
    }

    apply_pdf_color_mode(img, color_mode);
    return img;
}

const std::vector<DjvuDocument::DjvuWord>& DjvuDocument::ensure_words_locked(int page) const {
    static const std::vector<DjvuWord> kEmpty;
    if (page < 0 || page >= page_count_ || doc_ == nullptr) {
        return kEmpty;
    }
    const std::size_t idx = static_cast<std::size_t>(page);
    if (words_loaded_[idx]) {
        return words_cache_[idx];
    }
    words_loaded_[idx] = true;

    const PageMetrics metrics = ensure_page_metrics_locked(page);
    if (metrics.width_px <= 0 || metrics.height_px <= 0) {
        return words_cache_[idx];
    }

    miniexp_t text_expr = miniexp_dummy;
    while ((text_expr = ddjvu_document_get_pagetext(doc_, page, nullptr)) == miniexp_dummy) {
        pump_messages_locked(true);
    }
    DdjvuMiniexpGuard text_guard(doc_, text_expr);
    if (text_expr == miniexp_nil || !miniexp_consp(text_expr)) {
        return words_cache_[idx];
    }

    const double scale_x = metrics.point_size.width() / static_cast<double>(metrics.width_px);
    const double scale_y = metrics.point_size.height() / static_cast<double>(metrics.height_px);
    collect_pagetext_words(text_expr, metrics.height_px, scale_x, scale_y, false,
                           words_cache_[idx]);
    return words_cache_[idx];
}

PdfTextSelection DjvuDocument::select_range(int page, QPointF a_pt, QPointF b_pt) const {
    PdfTextSelection result;
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    const auto& words = ensure_words_locked(page);
    if (words.empty()) {
        return result;
    }

    auto nearest_word_index = [&words](QPointF pt) -> std::size_t {
        std::size_t best_idx = 0;
        double best_dist = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < words.size(); ++i) {
            const double d = point_to_rect_distance_sq(words[i].rect_pt, pt);
            if (d < best_dist) {
                best_dist = d;
                best_idx = i;
                if (d == 0.0) {
                    break;
                }
            }
        }
        return best_idx;
    };

    const std::size_t idx_a = nearest_word_index(a_pt);
    const std::size_t idx_b = nearest_word_index(b_pt);
    const std::size_t start = std::min(idx_a, idx_b);
    const std::size_t end = std::max(idx_a, idx_b);

    result.quads_pt.reserve(std::min<std::size_t>(end - start + 1, kMaxSelectionQuads));
    for (std::size_t i = start; i <= end; ++i) {
        if (!result.text.isEmpty()) {
            result.text.append(words[i - 1].ends_line ? QLatin1Char('\n') : QLatin1Char(' '));
        }
        result.text.append(words[i].text);
        if (static_cast<int>(result.quads_pt.size()) < kMaxSelectionQuads) {
            result.quads_pt.push_back(QPolygonF(words[i].rect_pt));
        }
    }
    return result;
}

PdfTextSelection DjvuDocument::select_word_at(int page, QPointF pt) const {
    PdfTextSelection result;
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    const auto& words = ensure_words_locked(page);
    for (const DjvuWord& w : words) {
        if (w.rect_pt.adjusted(-2.0, -2.0, 2.0, 2.0).contains(pt)) {
            result.text = w.text;
            result.quads_pt.push_back(QPolygonF(w.rect_pt));
            break;
        }
    }
    return result;
}

PdfTextSelection DjvuDocument::select_sentence_at(int page, QPointF pt) const {
    PdfTextSelection result;
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    const auto& words = ensure_words_locked(page);
    if (words.empty()) {
        return result;
    }

    int hit_word = -1;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i].rect_pt.adjusted(-2.0, -2.0, 2.0, 2.0).contains(pt)) {
            hit_word = static_cast<int>(i);
            break;
        }
    }
    if (hit_word < 0) {
        return result;
    }

    QString page_text;
    std::vector<int> word_for_utf16;
    int anchor_idx = -1;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (!page_text.isEmpty()) {
            page_text.append(words[i - 1].ends_line ? QLatin1Char('\n') : QLatin1Char(' '));
            word_for_utf16.push_back(-1);
        }
        if (static_cast<int>(i) == hit_word) {
            anchor_idx = static_cast<int>(page_text.size());
        }
        page_text.append(words[i].text);
        word_for_utf16.resize(static_cast<std::size_t>(page_text.size()), static_cast<int>(i));
    }

    if (page_text.isEmpty() || anchor_idx < 0) {
        return result;
    }

    const auto [start, end] = find_sentence_bounds(page_text, anchor_idx);
    if (end <= start) {
        return result;
    }

    result.text = page_text.mid(start, end - start).trimmed();

    int last_word = -1;
    bool has_line_rect = false;
    QRectF line_rect;
    const auto flush_line = [&]() {
        if (has_line_rect && static_cast<int>(result.quads_pt.size()) < kMaxSelectionQuads) {
            result.quads_pt.push_back(QPolygonF(line_rect));
        }
        has_line_rect = false;
    };

    for (int i = start; i < end; ++i) {
        const int wi = word_for_utf16[static_cast<std::size_t>(i)];
        if (wi < 0 || wi == last_word) {
            continue;
        }
        last_word = wi;
        const DjvuWord& w = words[static_cast<std::size_t>(wi)];
        if (has_line_rect) {
            line_rect = line_rect.united(w.rect_pt);
        } else {
            line_rect = w.rect_pt;
            has_line_rect = true;
        }
        if (w.ends_line) {
            flush_line();
        }
    }
    flush_line();
    return result;
}

PdfTextSelection DjvuDocument::select_all_text(int page) const {
    PdfTextSelection result;
    std::lock_guard<std::mutex> lock(djvu_mutex_);
    const auto& words = ensure_words_locked(page);
    result.quads_pt.reserve(std::min<std::size_t>(words.size(), kMaxSelectionQuads));
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (!result.text.isEmpty()) {
            result.text.append(words[i - 1].ends_line ? QLatin1Char('\n') : QLatin1Char(' '));
        }
        result.text.append(words[i].text);
        if (static_cast<int>(result.quads_pt.size()) < kMaxSelectionQuads) {
            result.quads_pt.push_back(QPolygonF(words[i].rect_pt));
        }
    }
    return result;
}

std::vector<PdfSearchHit> DjvuDocument::search_page(int page, const QString& query) const {
    std::vector<PdfSearchHit> hits;
    const QString needle = query.trimmed();
    if (needle.isEmpty()) {
        return hits;
    }

    std::lock_guard<std::mutex> lock(djvu_mutex_);
    const auto& words = ensure_words_locked(page);
    if (words.empty()) {
        return hits;
    }

    struct WordSpan {
        int start = 0;
        int end = 0;
        std::size_t word_idx = 0;
    };

    QString page_text;
    std::vector<WordSpan> spans;
    spans.reserve(words.size());
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (!page_text.isEmpty()) {
            page_text.append(QLatin1Char(' '));
        }
        const int s = static_cast<int>(page_text.size());
        page_text.append(words[i].text);
        const int e = static_cast<int>(page_text.size());
        spans.push_back(WordSpan{s, e, i});
    }

    int pos = 0;
    while ((pos = page_text.indexOf(needle, pos, Qt::CaseInsensitive)) >= 0) {
        const int match_end = pos + static_cast<int>(needle.size());
        PdfSearchHit hit;
        hit.page = page;
        hit.context = extract_context_snippet(page_text, pos, static_cast<int>(needle.size()));

        for (const WordSpan& span : spans) {
            if (span.end <= pos) {
                continue;
            }
            if (span.start >= match_end) {
                break;
            }
            const QRectF& r = words[span.word_idx].rect_pt;
            if (hit.quads_pt.empty()) {
                hit.location_pt = r.topLeft();
            }
            hit.quads_pt.push_back(QPolygonF(r));
        }

        if (!hit.quads_pt.empty()) {
            hits.push_back(std::move(hit));
            if (static_cast<int>(hits.size()) >= kMaxSearchHitsPerPage) {
                break;
            }
        }
        pos += std::max(1, static_cast<int>(needle.size()));
    }
    return hits;
}

}  // namespace mouse

#endif

