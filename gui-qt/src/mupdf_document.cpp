#include "mupdf_document.hpp"

#include <QByteArray>
#include <QColor>
#include <QFile>
#ifdef MOUSE_HAS_QT_PDF_FALLBACK
#include <QPainter>
#include <QPdfDocument>
#endif
#include <algorithm>
#include <cmath>
#include <cstring>

namespace mouse {

#ifdef MOUSE_HAS_MUPDF

namespace {

constexpr int kMaxSelectionQuads = 4096;
constexpr int kMaxSearchHitsPerPage = 512;
constexpr size_t kMuPdfStoreBytes = 128u << 20;

// Small C-frame wrappers around fz_try/fz_catch prevent GCC -Wclobbered warnings
// on C++ objects (std::vector, std::shared_ptr, loop variables) in outer frames.
bool try_open_document(fz_context* ctx,
                       const char* utf8_path,
                       fz_document** doc_out,
                       int* pages_out,
                       const char** err_out) {
    fz_document* volatile opened = nullptr;
    int volatile count = 0;
    const char* volatile err = nullptr;

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        opened = fz_open_document(ctx, utf8_path);
        count = fz_count_pages(ctx, opened);
    }
    fz_catch(ctx) {
        err = fz_caught_message(ctx);
        if (opened != nullptr) {
            fz_drop_document(ctx, opened);
            opened = nullptr;
        }
        count = 0;
    }

    if (opened != nullptr && count <= 0) {
        fz_drop_document(ctx, opened);
        opened = nullptr;
        count = 0;
    }

    *doc_out = opened;
    *pages_out = count;
    *err_out = err;
    return opened != nullptr && count > 0;
}

[[maybe_unused]] bool try_open_document_from_memory(fz_context* ctx,
                                                    const char* magic,
                                                    const unsigned char* data,
                                                    size_t len,
                                                    fz_document** doc_out,
                                                    int* pages_out,
                                                    const char** err_out) {
    fz_stream* volatile stream = nullptr;
    fz_document* volatile opened = nullptr;
    int volatile count = 0;
    const char* volatile err = nullptr;

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        stream = fz_open_memory(ctx, data, len);
        opened = fz_open_document_with_stream(ctx, magic, stream);
        count = fz_count_pages(ctx, opened);
    }
    fz_always(ctx) {
        if (stream != nullptr) {
            fz_drop_stream(ctx, stream);
            stream = nullptr;
        }
    }
    fz_catch(ctx) {
        err = fz_caught_message(ctx);
        if (opened != nullptr) {
            fz_drop_document(ctx, opened);
            opened = nullptr;
        }
        count = 0;
    }

    if (opened != nullptr && count <= 0) {
        fz_drop_document(ctx, opened);
        opened = nullptr;
        count = 0;
    }

    *doc_out = opened;
    *pages_out = count;
    *err_out = err;
    return opened != nullptr && count > 0;
}

fz_rect try_bound_page(fz_context* ctx, fz_document* doc, int page) {
    fz_page* volatile pg = nullptr;
    float volatile x0 = 0.0f;
    float volatile y0 = 0.0f;
    float volatile x1 = 612.0f;
    float volatile y1 = 792.0f;
    fz_try(ctx) {
        pg = fz_load_page(ctx, doc, page);
        const fz_rect r = fz_bound_page(ctx, pg);
        x0 = r.x0;
        y0 = r.y0;
        x1 = r.x1;
        y1 = r.y1;
    }
    fz_always(ctx) {
        if (pg != nullptr) {
            fz_drop_page(ctx, pg);
        }
    }
    fz_catch(ctx) {
        x0 = 0.0f;
        y0 = 0.0f;
        x1 = 612.0f;
        y1 = 792.0f;
    }
    if ((x1 - x0) <= 1.0f || (y1 - y0) <= 1.0f) {
        return fz_make_rect(0, 0, 612, 792);
    }
    return fz_make_rect(x0, y0, x1, y1);
}

fz_display_list* try_create_display_list(fz_context* ctx, fz_document* doc, int page) {
    fz_page* volatile pg = nullptr;
    fz_display_list* volatile list = nullptr;
    fz_try(ctx) {
        pg = fz_load_page(ctx, doc, page);
        list = fz_new_display_list_from_page(ctx, pg);
    }
    fz_always(ctx) {
        if (pg != nullptr) {
            fz_drop_page(ctx, pg);
        }
    }
    fz_catch(ctx) {
        if (list != nullptr) {
            fz_drop_display_list(ctx, list);
            list = nullptr;
        }
    }
    return list;
}

struct FzContextDeleter {
    void operator()(fz_context* ctx) const noexcept {
        if (ctx != nullptr) {
            fz_drop_context(ctx);
        }
    }
};
using FzContextPtr = std::unique_ptr<fz_context, FzContextDeleter>;

struct FzDisplayListGuard {
    fz_context* ctx = nullptr;
    fz_display_list* list = nullptr;
    FzDisplayListGuard(fz_context* c, fz_display_list* l) noexcept : ctx(c), list(l) {}
    ~FzDisplayListGuard() {
        if (ctx != nullptr && list != nullptr) {
            fz_drop_display_list(ctx, list);
        }
    }
    FzDisplayListGuard(const FzDisplayListGuard&) = delete;
    FzDisplayListGuard& operator=(const FzDisplayListGuard&) = delete;
};

struct FzStextPageGuard {
    fz_context* ctx = nullptr;
    fz_stext_page* page = nullptr;
    FzStextPageGuard(fz_context* c, fz_stext_page* p) noexcept : ctx(c), page(p) {}
    ~FzStextPageGuard() {
        if (ctx != nullptr && page != nullptr) {
            fz_drop_stext_page(ctx, page);
        }
    }
    FzStextPageGuard(const FzStextPageGuard&) = delete;
    FzStextPageGuard& operator=(const FzStextPageGuard&) = delete;
};

struct FzAllocGuard {
    fz_context* ctx = nullptr;
    void* ptr = nullptr;
    FzAllocGuard(fz_context* c, void* p) noexcept : ctx(c), ptr(p) {}
    ~FzAllocGuard() {
        if (ctx != nullptr && ptr != nullptr) {
            fz_free(ctx, ptr);
        }
    }
    FzAllocGuard(const FzAllocGuard&) = delete;
    FzAllocGuard& operator=(const FzAllocGuard&) = delete;
};

struct FzOutlineGuard {
    fz_context* ctx = nullptr;
    fz_outline* outline = nullptr;
    FzOutlineGuard(fz_context* c, fz_outline* o) noexcept : ctx(c), outline(o) {}
    ~FzOutlineGuard() {
        if (ctx != nullptr && outline != nullptr) {
            fz_drop_outline(ctx, outline);
        }
    }
    FzOutlineGuard(const FzOutlineGuard&) = delete;
    FzOutlineGuard& operator=(const FzOutlineGuard&) = delete;
};

struct FzLinkGuard {
    fz_context* ctx = nullptr;
    fz_link* links = nullptr;
    FzLinkGuard(fz_context* c, fz_link* l) noexcept : ctx(c), links(l) {}
    ~FzLinkGuard() {
        if (ctx != nullptr && links != nullptr) {
            fz_drop_link(ctx, links);
        }
    }
    FzLinkGuard(const FzLinkGuard&) = delete;
    FzLinkGuard& operator=(const FzLinkGuard&) = delete;
};

int try_page_number_from_location(fz_context* ctx, fz_document* doc, fz_location loc) {
    int volatile page_num = -1;
    fz_try(ctx) {
        page_num = fz_page_number_from_location(ctx, doc, loc);
    }
    fz_catch(ctx) {
        page_num = -1;
    }
    return page_num;
}

fz_stext_page* try_create_stext_page(fz_context* ctx, fz_display_list* list) {
    fz_stext_page* volatile st = nullptr;
    fz_stext_options opts = {};
    fz_try(ctx) {
        st = fz_new_stext_page_from_display_list(ctx, list, &opts);
    }
    fz_catch(ctx) {
        if (st != nullptr) {
            fz_drop_stext_page(ctx, st);
            st = nullptr;
        }
    }
    return st;
}

fz_outline* try_load_outline(fz_context* ctx, fz_document* doc) {
    fz_outline* volatile outline = nullptr;
    fz_try(ctx) {
        outline = fz_load_outline(ctx, doc);
    }
    fz_catch(ctx) {
        outline = nullptr;
    }
    return outline;
}

fz_link* try_load_links(fz_context* ctx, fz_document* doc, int page) {
    fz_page* volatile pg = nullptr;
    fz_link* volatile raw_links = nullptr;
    fz_try(ctx) {
        pg = fz_load_page(ctx, doc, page);
        raw_links = fz_load_links(ctx, pg);
    }
    fz_always(ctx) {
        if (pg != nullptr) {
            fz_drop_page(ctx, pg);
        }
    }
    fz_catch(ctx) {
        if (raw_links != nullptr) {
            fz_drop_link(ctx, raw_links);
            raw_links = nullptr;
        }
    }
    return raw_links;
}

int try_resolve_link_page(fz_context* ctx,
                          fz_document* doc,
                          const char* uri,
                          float* tx,
                          float* ty) {
    int volatile dest_page = -1;
    fz_try(ctx) {
        const fz_location loc = fz_resolve_link(ctx, doc, uri, tx, ty);
        dest_page = fz_page_number_from_location(ctx, doc, loc);
    }
    fz_catch(ctx) {
        dest_page = -1;
    }
    return dest_page;
}

struct RenderWarningState {
    bool saw_truncated_image = false;
    fz_warning_cb* prev_cb = nullptr;
    void* prev_user = nullptr;
};

void on_render_warning(void* user, const char* message) {
    auto* state = static_cast<RenderWarningState*>(user);
    if (state != nullptr) {
        if (message != nullptr && std::strstr(message, "padding truncated image") != nullptr) {
            state->saw_truncated_image = true;
            return;
        }
        if (state->prev_cb != nullptr) {
            state->prev_cb(state->prev_user, message);
            return;
        }
    }
    fz_default_warning_callback(nullptr, message);
}

bool try_render_display_list(fz_context* ctx,
                             fz_display_list* list,
                             int w,
                             int h,
                             unsigned char* bits,
                             fz_matrix ctm,
                             bool* saw_truncated_image_out = nullptr) {
    fz_pixmap* volatile pix = nullptr;
    fz_device* volatile dev = nullptr;
    fz_cookie cookie = {};
    bool volatile ok = true;

    RenderWarningState warn_state;
    warn_state.prev_cb = fz_warning_callback(ctx, &warn_state.prev_user);
    fz_set_warning_callback(ctx, &on_render_warning, &warn_state);

    fz_try(ctx) {
        const fz_irect bbox = fz_make_irect(0, 0, w, h);
        pix = fz_new_pixmap_with_bbox_and_data(
            ctx, fz_device_bgr(ctx), bbox, nullptr, 1, bits);
        fz_clear_pixmap_with_value(ctx, pix, 255);
        dev = fz_new_draw_device(ctx, fz_identity, pix);
        fz_run_display_list(ctx, list, dev, ctm, fz_infinite_rect, &cookie);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        if (dev != nullptr) {
            fz_drop_device(ctx, dev);
        }
        if (pix != nullptr) {
            fz_drop_pixmap(ctx, pix);
        }
        fz_set_warning_callback(ctx, warn_state.prev_cb, warn_state.prev_user);
    }
    fz_catch(ctx) {
        ok = false;
    }
    if (saw_truncated_image_out != nullptr) {
        *saw_truncated_image_out = warn_state.saw_truncated_image;
    }
    return ok;
}

int try_highlight_and_copy(fz_context* ctx,
                           fz_stext_page* st,
                           fz_point fa,
                           fz_point fb,
                           fz_quad* quads,
                           int max_quads,
                           char** copied_out) {
    int volatile count = 0;
    char* volatile copied = nullptr;
    fz_try(ctx) {
        count = fz_highlight_selection(ctx, st, fa, fb, quads, max_quads);
        copied = fz_copy_selection(ctx, st, fa, fb, 0);
    }
    fz_catch(ctx) {
        count = 0;
        if (copied != nullptr) {
            fz_free(ctx, copied);
            copied = nullptr;
        }
    }
    *copied_out = copied;
    return count;
}

int try_snap_word_and_copy(fz_context* ctx,
                           fz_stext_page* st,
                           fz_point pt,
                           fz_quad* quads,
                           int max_quads,
                           char** copied_out) {
    fz_point fa = pt;
    fz_point fb = pt;
    int volatile count = 0;
    char* volatile copied = nullptr;
    fz_try(ctx) {
        (void)fz_snap_selection(ctx, st, &fa, &fb, FZ_SELECT_WORDS);
        count = fz_highlight_selection(ctx, st, fa, fb, quads, max_quads);
        copied = fz_copy_selection(ctx, st, fa, fb, 0);
    }
    fz_catch(ctx) {
        count = 0;
        if (copied != nullptr) {
            fz_free(ctx, copied);
            copied = nullptr;
        }
    }
    *copied_out = copied;
    return count;
}

struct SearchCallbackState {
    std::vector<PdfSearchHit>* hits = nullptr;
    int page = 0;
    QPointF origin;
};

void populate_hit_contexts(const fz_stext_page* st, SearchCallbackState* state) {
    if (st == nullptr || state == nullptr || state->hits == nullptr || state->hits->empty()) {
        return;
    }

    struct StextLineInfo {
        double y_mid = 0.0;
        QString text;
    };
    std::vector<StextLineInfo> lines;

    for (const fz_stext_block* blk = st->first_block; blk != nullptr; blk = blk->next) {
        if (blk->type != FZ_STEXT_BLOCK_TEXT) {
            continue;
        }
        for (const fz_stext_line* ln = blk->u.t.first_line; ln != nullptr; ln = ln->next) {
            QString line_text;
            for (const fz_stext_char* ch = ln->first_char; ch != nullptr; ch = ch->next) {
                if (ch->c <= 0 || ch->c > 0x10FFFF) {
                    continue;
                }
                const char32_t cp = static_cast<char32_t>(ch->c);
                if (QChar::requiresSurrogates(cp)) {
                    line_text.append(QChar(QChar::highSurrogate(cp)));
                    line_text.append(QChar(QChar::lowSurrogate(cp)));
                } else {
                    line_text.append(QChar(static_cast<char16_t>(cp)));
                }
            }
            const QString simplified = line_text.simplified();
            if (simplified.isEmpty()) {
                continue;
            }
            double y_mid = 0.5 * (static_cast<double>(ln->bbox.y0) +
                                  static_cast<double>(ln->bbox.y1));
            if (ln->bbox.y1 < ln->bbox.y0 && ln->first_char != nullptr) {
                y_mid = static_cast<double>(ln->first_char->origin.y);
            }
            lines.push_back(StextLineInfo{y_mid, simplified});
        }
    }

    if (lines.empty()) {
        return;
    }

    for (PdfSearchHit& hit : *state->hits) {
        const double target_y = hit.location_pt.y() + state->origin.y();
        QString combined;
        for (const StextLineInfo& ln : lines) {
            if (std::abs(ln.y_mid - target_y) <= 36.0) {
                if (!combined.isEmpty()) {
                    combined.append(QLatin1Char(' '));
                }
                combined.append(ln.text);
            }
        }
        hit.context = combined.simplified();
    }
}

bool try_search_stext(fz_context* ctx,
                      fz_stext_page* st,
                      const char* needle,
                      fz_search_callback_fn* cb,
                      SearchCallbackState* state) {
    bool volatile ok = true;
    fz_try(ctx) {
        fz_search_stext_page_cb(ctx, st, needle, cb, state);
    }
    fz_catch(ctx) {
        ok = false;
    }
    return ok;
}

[[nodiscard]] QPolygonF quad_to_polygon(const fz_quad& q, QPointF origin) {
    QPolygonF poly;
    poly.reserve(4);
    poly.append(QPointF(q.ul.x - origin.x(), q.ul.y - origin.y()));
    poly.append(QPointF(q.ur.x - origin.x(), q.ur.y - origin.y()));
    poly.append(QPointF(q.lr.x - origin.x(), q.lr.y - origin.y()));
    poly.append(QPointF(q.ll.x - origin.x(), q.ll.y - origin.y()));
    return poly;
}

void convert_outline_list(fz_context* ctx,
                          fz_document* doc,
                          const fz_outline* item,
                          const std::vector<fz_rect>& page_bounds,
                          std::vector<PdfOutlineNode>& out) {
    for (const fz_outline* cur = item; cur != nullptr; cur = cur->next) {
        PdfOutlineNode node;
        if (cur->title != nullptr) {
            node.title = QString::fromUtf8(cur->title);
        }
        int page_num = try_page_number_from_location(ctx, doc, cur->page);
        float px = cur->x;
        float py = cur->y;

        if (cur->uri != nullptr && *cur->uri != '\0') {
            if (fz_is_external_link(ctx, cur->uri)) {
                node.uri = QString::fromUtf8(cur->uri);
            } else if (page_num < 0) {
                page_num = try_resolve_link_page(ctx, doc, cur->uri, &px, &py);
            }
        }

        if (page_num >= 0 && page_num < static_cast<int>(page_bounds.size())) {
            node.page = page_num;
            const fz_rect& b = page_bounds[static_cast<std::size_t>(page_num)];
            const double lx = std::isfinite(px) ? std::max(0.0, static_cast<double>(px - b.x0)) : 0.0;
            const double ly = std::isfinite(py) ? std::max(0.0, static_cast<double>(py - b.y0)) : 0.0;
            node.location_pt = QPointF(lx, ly);
        }

        if (cur->down != nullptr) {
            convert_outline_list(ctx, doc, cur->down, page_bounds, node.children);
        }
        out.push_back(std::move(node));
    }
}

int on_mupdf_search_hit(fz_context*,
                        void* opaque,
                        int num_quads,
                        fz_quad* hit_bbox) {
    try {
        auto* state = static_cast<SearchCallbackState*>(opaque);
        if (state == nullptr || state->hits == nullptr || num_quads <= 0 || hit_bbox == nullptr) {
            return 0;
        }
        if (static_cast<int>(state->hits->size()) >= kMaxSearchHitsPerPage) {
            return 1;
        }
        PdfSearchHit hit;
        hit.page = state->page;
        hit.quads_pt.reserve(static_cast<std::size_t>(num_quads));
        for (int i = 0; i < num_quads; ++i) {
            hit.quads_pt.push_back(quad_to_polygon(hit_bbox[i], state->origin));
        }
        hit.location_pt = QPointF(
            std::max(0.0, static_cast<double>(hit_bbox[0].ul.x) - state->origin.x()),
            std::max(0.0, static_cast<double>(hit_bbox[0].ul.y) - state->origin.y()));
        state->hits->push_back(std::move(hit));
        return 0;
    } catch (...) {
        return 1;
    }
}

}  // namespace

void MuPdfDocument::lock_mutex(void* user, int lock) {
    if (user == nullptr || lock < 0 || lock >= FZ_LOCK_MAX) {
        return;
    }
    auto* arr = static_cast<std::array<std::mutex, FZ_LOCK_MAX>*>(user);
    (*arr)[static_cast<std::size_t>(lock)].lock();
}

void MuPdfDocument::unlock_mutex(void* user, int lock) {
    if (user == nullptr || lock < 0 || lock >= FZ_LOCK_MAX) {
        return;
    }
    auto* arr = static_cast<std::array<std::mutex, FZ_LOCK_MAX>*>(user);
    (*arr)[static_cast<std::size_t>(lock)].unlock();
}

MuPdfDocument::~MuPdfDocument() {
    if (base_ctx_ == nullptr) {
        return;
    }
    for (fz_stext_page* st : stext_pages_) {
        if (st != nullptr) {
            fz_drop_stext_page(base_ctx_, st);
        }
    }
    stext_pages_.clear();

    for (fz_display_list* list : display_lists_) {
        if (list != nullptr) {
            fz_drop_display_list(base_ctx_, list);
        }
    }
    display_lists_.clear();

    if (doc_ != nullptr) {
        fz_drop_document(base_ctx_, doc_);
        doc_ = nullptr;
    }

    fz_drop_context(base_ctx_);
    base_ctx_ = nullptr;
}

std::shared_ptr<MuPdfDocument> MuPdfDocument::open(const QString& file_path, QString* error_out) {
    if (file_path.isEmpty()) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("Empty PDF file path");
        }
        return nullptr;
    }

    auto instance = std::shared_ptr<MuPdfDocument>(new MuPdfDocument());
    instance->locks_ctx_.user = &instance->locks_;
    instance->locks_ctx_.lock = &MuPdfDocument::lock_mutex;
    instance->locks_ctx_.unlock = &MuPdfDocument::unlock_mutex;

    instance->base_ctx_ = fz_new_context(nullptr, &instance->locks_ctx_, kMuPdfStoreBytes);
    if (instance->base_ctx_ == nullptr) {
        if (error_out != nullptr) {
            *error_out = QStringLiteral("Failed to create MuPDF context");
        }
        return nullptr;
    }

    const QByteArray utf8_path = file_path.toUtf8();
    const char* err_msg = nullptr;
    fz_document* opened_doc = nullptr;
    int pages = 0;
    bool open_attempted = false;

#ifdef _WIN32
    // On Windows, holding an open OS file handle via fz_open_document prevents
    // atomic rename/overwrite (e.g. LaTeX live-reload or library file renames).
    // Buffer reasonably sized PDFs into memory and close the OS handle immediately.
    constexpr qint64 kMaxInMemoryPdfBytes = 64LL * 1024 * 1024;
    QFile file(file_path);
    const qint64 file_size = file.size();
    if (file_size > 0 && file_size <= kMaxInMemoryPdfBytes && file.open(QIODevice::ReadOnly)) {
        instance->file_bytes_ = file.readAll();
        file.close();
        if (!instance->file_bytes_.isEmpty()) {
            open_attempted = true;
            if (!try_open_document_from_memory(
                    instance->base_ctx_,
                    utf8_path.constData(),
                    reinterpret_cast<const unsigned char*>(instance->file_bytes_.constData()),
                    static_cast<size_t>(instance->file_bytes_.size()),
                    &opened_doc,
                    &pages,
                    &err_msg)) {
                if (error_out != nullptr) {
                    *error_out = err_msg ? QString::fromUtf8(err_msg)
                                         : QStringLiteral("Document has no pages");
                }
                return nullptr;
            }
        }
    }
#endif

    if (!open_attempted &&
        !try_open_document(instance->base_ctx_, utf8_path.constData(), &opened_doc, &pages, &err_msg)) {
        if (error_out != nullptr) {
            *error_out = err_msg ? QString::fromUtf8(err_msg)
                                 : QStringLiteral("Document has no pages");
        }
        return nullptr;
    }

    instance->file_path_ = file_path;
    instance->doc_ = opened_doc;
    instance->page_count_ = pages;
    instance->page_bounds_.resize(static_cast<std::size_t>(pages), fz_make_rect(0, 0, 612, 792));
    instance->display_lists_.assign(static_cast<std::size_t>(pages), nullptr);
    instance->stext_pages_.assign(static_cast<std::size_t>(pages), nullptr);
    instance->links_loaded_.assign(static_cast<std::size_t>(pages), false);
    instance->links_cache_.resize(static_cast<std::size_t>(pages));

    for (int i = 0; i < pages; ++i) {
        instance->page_bounds_[static_cast<std::size_t>(i)] =
            try_bound_page(instance->base_ctx_, opened_doc, i);
    }

    return instance;
}

QSizeF MuPdfDocument::page_point_size(int page) const {
    if (page < 0 || page >= page_count_) {
        return {};
    }
    const fz_rect& b = page_bounds_[static_cast<std::size_t>(page)];
    return QSizeF(static_cast<double>(b.x1 - b.x0), static_cast<double>(b.y1 - b.y0));
}

QPointF MuPdfDocument::page_origin_pt(int page) const noexcept {
    if (page < 0 || page >= page_count_) {
        return {};
    }
    const fz_rect& b = page_bounds_[static_cast<std::size_t>(page)];
    return QPointF(static_cast<double>(b.x0), static_cast<double>(b.y0));
}

fz_display_list* MuPdfDocument::retain_display_list(fz_context* ctx, int page) const {
    if (ctx == nullptr || doc_ == nullptr || page < 0 || page >= page_count_) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(doc_mutex_);
    const std::size_t idx = static_cast<std::size_t>(page);
    if (display_lists_[idx] != nullptr) {
        return fz_keep_display_list(ctx, display_lists_[idx]);
    }

    // Clear cached store entries before building a new display list to work around
    // a MuPDF 1.27 store-collision bug where a previously cached ICCBased colorspace
    // causes subsequent Indexed images on later pages to be decoded with 3 components
    // instead of 1 (producing 3x horizontal tiling and black-padded bottom rows).
    fz_empty_store(ctx);
    fz_display_list* list = try_create_display_list(ctx, doc_, page);
    if (list == nullptr) {
        return nullptr;
    }
    display_lists_[idx] = list;
    return fz_keep_display_list(ctx, list);
}

fz_stext_page* MuPdfDocument::retain_stext_page(fz_context* ctx, int page) const {
    if (ctx == nullptr || doc_ == nullptr || page < 0 || page >= page_count_) {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(stext_mutex_);
        const std::size_t idx = static_cast<std::size_t>(page);
        if (stext_pages_[idx] != nullptr) {
            return fz_keep_stext_page(ctx, stext_pages_[idx]);
        }
    }

    FzDisplayListGuard list(ctx, retain_display_list(ctx, page));
    if (list.list == nullptr) {
        return nullptr;
    }

    fz_stext_page* st = try_create_stext_page(ctx, list.list);
    if (st == nullptr) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(stext_mutex_);
    const std::size_t idx = static_cast<std::size_t>(page);
    if (stext_pages_[idx] == nullptr) {
        stext_pages_[idx] = st;
    } else {
        fz_drop_stext_page(ctx, st);
    }
    return fz_keep_stext_page(ctx, stext_pages_[idx]);
}

std::vector<PdfOutlineNode> MuPdfDocument::load_outline() const {
    std::vector<PdfOutlineNode> nodes;
    if (base_ctx_ == nullptr || doc_ == nullptr) {
        return nodes;
    }

    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return nodes;
    }

    std::lock_guard<std::mutex> lock(doc_mutex_);
    FzOutlineGuard outline(ctx.get(), try_load_outline(ctx.get(), doc_));
    if (outline.outline != nullptr) {
        convert_outline_list(ctx.get(), doc_, outline.outline, page_bounds_, nodes);
    }
    return nodes;
}

std::vector<PdfPageLink> MuPdfDocument::page_links(int page) const {
    if (base_ctx_ == nullptr || doc_ == nullptr || page < 0 || page >= page_count_) {
        return {};
    }

    {
        std::lock_guard<std::mutex> lock(doc_mutex_);
        const std::size_t idx = static_cast<std::size_t>(page);
        if (links_loaded_[idx]) {
            return links_cache_[idx];
        }
    }

    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return {};
    }

    std::lock_guard<std::mutex> lock(doc_mutex_);
    const std::size_t idx = static_cast<std::size_t>(page);
    if (links_loaded_[idx]) {
        return links_cache_[idx];
    }
    links_loaded_[idx] = true;

    FzLinkGuard raw_links(ctx.get(), try_load_links(ctx.get(), doc_, page));
    const fz_rect& b = page_bounds_[idx];
    std::vector<PdfPageLink> parsed;
    for (fz_link* cur = raw_links.links; cur != nullptr; cur = cur->next) {
        if (cur->uri == nullptr || *cur->uri == '\0') {
            continue;
        }
        PdfPageLink entry;
        entry.rect_pt = QRectF(static_cast<double>(cur->rect.x0 - b.x0),
                               static_cast<double>(cur->rect.y0 - b.y0),
                               static_cast<double>(cur->rect.x1 - cur->rect.x0),
                               static_cast<double>(cur->rect.y1 - cur->rect.y0));
        if (fz_is_external_link(ctx.get(), cur->uri)) {
            entry.external_uri = QString::fromUtf8(cur->uri);
            parsed.push_back(std::move(entry));
        } else {
            float tx = 0.0f;
            float ty = 0.0f;
            const int dest_page = try_resolve_link_page(ctx.get(), doc_, cur->uri, &tx, &ty);
            if (dest_page >= 0 && dest_page < page_count_) {
                entry.dest_page = dest_page;
                const fz_rect& db = page_bounds_[static_cast<std::size_t>(dest_page)];
                const double dx = std::isfinite(tx) ? std::max(0.0, static_cast<double>(tx - db.x0)) : 0.0;
                const double dy = std::isfinite(ty) ? std::max(0.0, static_cast<double>(ty - db.y0)) : 0.0;
                entry.dest_pt = QPointF(dx, dy);
                parsed.push_back(std::move(entry));
            }
        }
    }

    links_cache_[idx] = parsed;
    return parsed;
}

QImage MuPdfDocument::render_page(int page,
                                  QSize target_px,
                                  PdfColorMode color_mode,
                                  std::atomic<bool>* abort_flag) const {
    if (base_ctx_ == nullptr || doc_ == nullptr || page < 0 || page >= page_count_ ||
        target_px.width() <= 0 || target_px.height() <= 0) {
        return {};
    }
    if (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed)) {
        return {};
    }

    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return {};
    }

    FzDisplayListGuard list(ctx.get(), retain_display_list(ctx.get(), page));
    if (list.list == nullptr) {
        return {};
    }

    const fz_rect& bounds = page_bounds_[static_cast<std::size_t>(page)];
    const double pt_w = std::max(1.0, static_cast<double>(bounds.x1 - bounds.x0));
    const double pt_h = std::max(1.0, static_cast<double>(bounds.y1 - bounds.y0));
    const float sx = static_cast<float>(static_cast<double>(target_px.width()) / pt_w);
    const float sy = static_cast<float>(static_cast<double>(target_px.height()) / pt_h);
    const fz_matrix ctm =
        fz_concat(fz_translate(-bounds.x0, -bounds.y0), fz_scale(sx, sy));

    QImage img(target_px, QImage::Format_ARGB32);
    if (img.isNull()) {
        return {};
    }

    bool saw_truncated_image = false;
    const bool ok = try_render_display_list(
        ctx.get(), list.list, target_px.width(), target_px.height(), img.bits(), ctm,
        &saw_truncated_image);

    if (!ok || (abort_flag != nullptr && abort_flag->load(std::memory_order_relaxed))) {
        return {};
    }

#ifdef MOUSE_HAS_QT_PDF_FALLBACK
    if (saw_truncated_image) {
        std::lock_guard<std::mutex> lock(fallback_mutex_);
        if (!fallback_pdf_failed_ && !fallback_pdf_) {
            auto pdf = std::make_unique<QPdfDocument>();
            if (pdf->load(file_path_) == QPdfDocument::Error::None) {
                fallback_pdf_ = std::move(pdf);
            } else {
                fallback_pdf_failed_ = true;
            }
        }
        if (fallback_pdf_ != nullptr) {
            QImage fallback_img = fallback_pdf_->render(page, target_px);
            if (!fallback_img.isNull()) {
                QImage opaque(target_px, QImage::Format_ARGB32);
                opaque.fill(Qt::white);
                QPainter painter(&opaque);
                painter.drawImage(QRect(QPoint(0, 0), target_px), fallback_img);
                painter.end();
                img = std::move(opaque);
            }
        }
    }
#else
    (void)saw_truncated_image;
#endif

    apply_pdf_color_mode(img, color_mode);
    return img;
}

PdfTextSelection MuPdfDocument::select_range(int page, QPointF a_pt, QPointF b_pt) const {
    PdfTextSelection result;
    if (base_ctx_ == nullptr) {
        return result;
    }
    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return result;
    }

    FzStextPageGuard st(ctx.get(), retain_stext_page(ctx.get(), page));
    if (st.page == nullptr) {
        return result;
    }

    const QPointF origin = page_origin_pt(page);
    const fz_point fa = fz_make_point(static_cast<float>(a_pt.x() + origin.x()),
                                      static_cast<float>(a_pt.y() + origin.y()));
    const fz_point fb = fz_make_point(static_cast<float>(b_pt.x() + origin.x()),
                                      static_cast<float>(b_pt.y() + origin.y()));

    std::vector<fz_quad> quads(static_cast<std::size_t>(kMaxSelectionQuads));
    char* copied = nullptr;
    const int count = try_highlight_and_copy(
        ctx.get(), st.page, fa, fb, quads.data(), kMaxSelectionQuads, &copied);
    FzAllocGuard copied_guard(ctx.get(), copied);

    if (copied != nullptr) {
        result.text = QString::fromUtf8(copied);
    }

    const int n = std::clamp(count, 0, kMaxSelectionQuads);
    result.quads_pt.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        result.quads_pt.push_back(quad_to_polygon(quads[static_cast<std::size_t>(i)], origin));
    }
    return result;
}

PdfTextSelection MuPdfDocument::select_word_at(int page, QPointF pt) const {
    PdfTextSelection result;
    if (base_ctx_ == nullptr) {
        return result;
    }
    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return result;
    }

    FzStextPageGuard st(ctx.get(), retain_stext_page(ctx.get(), page));
    if (st.page == nullptr) {
        return result;
    }

    const QPointF origin = page_origin_pt(page);
    const fz_point fpt = fz_make_point(static_cast<float>(pt.x() + origin.x()),
                                       static_cast<float>(pt.y() + origin.y()));

    std::vector<fz_quad> quads(64);
    char* copied = nullptr;
    const int count = try_snap_word_and_copy(ctx.get(), st.page, fpt, quads.data(), 64, &copied);
    FzAllocGuard copied_guard(ctx.get(), copied);

    if (copied != nullptr) {
        result.text = QString::fromUtf8(copied).trimmed();
    }

    const int n = std::clamp(count, 0, 64);
    result.quads_pt.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        result.quads_pt.push_back(quad_to_polygon(quads[static_cast<std::size_t>(i)], origin));
    }
    return result;
}

PdfTextSelection MuPdfDocument::select_sentence_at(int page, QPointF pt) const {
    PdfTextSelection result;
    if (base_ctx_ == nullptr) {
        return result;
    }
    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return result;
    }

    FzStextPageGuard st(ctx.get(), retain_stext_page(ctx.get(), page));
    if (st.page == nullptr) {
        return result;
    }

    const QPointF origin = page_origin_pt(page);
    const fz_point fpt = fz_make_point(static_cast<float>(pt.x() + origin.x()),
                                       static_cast<float>(pt.y() + origin.y()));

    // Find the text block and character matching (or nearest to) the click point.
    const fz_stext_block* hit_block = nullptr;
    const fz_stext_char* hit_char = nullptr;
    double best_dist_sq = 12.0 * 12.0;

    for (const fz_stext_block* blk = st.page->first_block; blk != nullptr; blk = blk->next) {
        if (blk->type != FZ_STEXT_BLOCK_TEXT) {
            continue;
        }
        for (const fz_stext_line* ln = blk->u.t.first_line; ln != nullptr; ln = ln->next) {
            for (const fz_stext_char* ch = ln->first_char; ch != nullptr; ch = ch->next) {
                if (ch->c <= 0 || ch->c > 0x10FFFF) {
                    continue;
                }
                const fz_rect r = fz_rect_from_quad(ch->quad);
                if (fpt.x >= r.x0 - 2.0f && fpt.x <= r.x1 + 2.0f &&
                    fpt.y >= r.y0 - 2.0f && fpt.y <= r.y1 + 2.0f) {
                    hit_block = blk;
                    hit_char = ch;
                    best_dist_sq = -1.0;
                    break;
                }
                const double dx =
                    std::max({static_cast<double>(r.x0 - fpt.x), 0.0,
                              static_cast<double>(fpt.x - r.x1)});
                const double dy =
                    std::max({static_cast<double>(r.y0 - fpt.y), 0.0,
                              static_cast<double>(fpt.y - r.y1)});
                const double dist_sq = dx * dx + dy * dy;
                if (dist_sq < best_dist_sq) {
                    best_dist_sq = dist_sq;
                    hit_block = blk;
                    hit_char = ch;
                }
            }
            if (best_dist_sq < 0.0) {
                break;
            }
        }
        if (best_dist_sq < 0.0) {
            break;
        }
    }

    if (hit_block == nullptr || hit_char == nullptr) {
        return result;
    }

    struct CharRef {
        const fz_stext_char* ch = nullptr;
        const fz_stext_line* line = nullptr;
    };

    QString block_text;
    std::vector<CharRef> char_refs;
    int anchor_idx = -1;

    for (const fz_stext_line* ln = hit_block->u.t.first_line; ln != nullptr; ln = ln->next) {
        if (!block_text.isEmpty() && !block_text.back().isSpace()) {
            block_text.append(QLatin1Char(' '));
            char_refs.push_back(CharRef{});
        }
        for (const fz_stext_char* ch = ln->first_char; ch != nullptr; ch = ch->next) {
            if (ch->c <= 0 || ch->c > 0x10FFFF) {
                continue;
            }
            if (ch == hit_char) {
                anchor_idx = static_cast<int>(block_text.size());
            }
            const char32_t cp = static_cast<char32_t>(ch->c);
            if (QChar::requiresSurrogates(cp)) {
                block_text.append(QChar(QChar::highSurrogate(cp)));
                char_refs.push_back(CharRef{ch, ln});
                block_text.append(QChar(QChar::lowSurrogate(cp)));
                char_refs.push_back(CharRef{ch, ln});
            } else {
                block_text.append(QChar(static_cast<char16_t>(cp)));
                char_refs.push_back(CharRef{ch, ln});
            }
        }
    }

    if (block_text.isEmpty() || anchor_idx < 0) {
        return result;
    }

    const auto [start, end] = find_sentence_bounds(block_text, anchor_idx);
    if (end <= start) {
        return result;
    }

    result.text = block_text.mid(start, end - start).trimmed();

    // Merge consecutive horizontal characters on the same line into crisp line quads.
    const fz_stext_line* active_line = nullptr;
    bool active_horizontal = false;
    bool has_active_rect = false;
    fz_rect active_rect = fz_empty_rect;
    const fz_stext_char* last_ch = nullptr;

    const auto flush_active_rect = [&]() {
        if (has_active_rect && static_cast<int>(result.quads_pt.size()) < kMaxSelectionQuads) {
            result.quads_pt.push_back(quad_to_polygon(fz_quad_from_rect(active_rect), origin));
        }
        has_active_rect = false;
        active_line = nullptr;
    };

    for (int i = start; i < end; ++i) {
        const CharRef& ref = char_refs[static_cast<std::size_t>(i)];
        if (ref.ch == nullptr || ref.ch == last_ch) {
            continue;
        }
        last_ch = ref.ch;

        const bool horizontal = (std::abs(ref.line->dir.y) <= 0.01f && ref.line->dir.x >= 0.0f);
        if (!horizontal) {
            flush_active_rect();
            if (static_cast<int>(result.quads_pt.size()) < kMaxSelectionQuads) {
                result.quads_pt.push_back(quad_to_polygon(ref.ch->quad, origin));
            }
            continue;
        }

        const fz_rect r = fz_rect_from_quad(ref.ch->quad);
        if (has_active_rect && ref.line == active_line && active_horizontal) {
            active_rect = fz_union_rect(active_rect, r);
        } else {
            flush_active_rect();
            active_line = ref.line;
            active_horizontal = true;
            active_rect = r;
            has_active_rect = true;
        }
    }
    flush_active_rect();

    return result;
}

PdfTextSelection MuPdfDocument::select_all_text(int page) const {
    const QSizeF sz = page_point_size(page);
    if (!sz.isValid()) {
        return {};
    }
    return select_range(page, QPointF(0.0, 0.0), QPointF(sz.width(), sz.height()));
}

std::vector<PdfSearchHit> MuPdfDocument::search_page(int page, const QString& query) const {
    std::vector<PdfSearchHit> hits;
    const QString cleaned = query.trimmed();
    if (cleaned.isEmpty() || base_ctx_ == nullptr) {
        return hits;
    }

    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return hits;
    }

    FzStextPageGuard st(ctx.get(), retain_stext_page(ctx.get(), page));
    if (st.page == nullptr) {
        return hits;
    }

    const QByteArray needle = cleaned.toUtf8();
    SearchCallbackState cb_state;
    cb_state.hits = &hits;
    cb_state.page = page;
    cb_state.origin = page_origin_pt(page);

    if (!try_search_stext(ctx.get(), st.page, needle.constData(), &on_mupdf_search_hit, &cb_state)) {
        hits.clear();
    } else if (!hits.empty()) {
        // Run C++ allocating context extraction outside MuPDF's fz_try/setjmp frame.
        populate_hit_contexts(st.page, &cb_state);
    }

    return hits;
}

std::vector<PageHorizontalBox> MuPdfDocument::page_horizontal_boxes(int page) const {
    std::vector<PageHorizontalBox> boxes;
    if (base_ctx_ == nullptr || page < 0 || page >= page_count_ ||
        static_cast<std::size_t>(page) >= page_bounds_.size()) {
        return boxes;
    }

    const fz_rect pb = page_bounds_[static_cast<std::size_t>(page)];
    const double page_w = static_cast<double>(pb.x1 - pb.x0);
    const double page_h = static_cast<double>(pb.y1 - pb.y0);
    if (page_w <= 1.0 || page_h <= 1.0) {
        return boxes;
    }

    FzContextPtr ctx(fz_clone_context(base_ctx_));
    if (!ctx) {
        return boxes;
    }

    FzStextPageGuard st(ctx.get(), retain_stext_page(ctx.get(), page));
    if (st.page == nullptr) {
        return boxes;
    }

    for (const fz_stext_block* blk = st.page->first_block; blk != nullptr; blk = blk->next) {
        if (blk->type == FZ_STEXT_BLOCK_IMAGE) {
            const double lf = std::clamp((static_cast<double>(blk->bbox.x0) - pb.x0) / page_w, 0.0, 1.0);
            const double rf = std::clamp((static_cast<double>(blk->bbox.x1) - pb.x0) / page_w, 0.0, 1.0);
            const double tf = std::clamp((static_cast<double>(blk->bbox.y0) - pb.y0) / page_h, 0.0, 1.0);
            const double bf = std::clamp((static_cast<double>(blk->bbox.y1) - pb.y0) / page_h, 0.0, 1.0);
            if (rf > lf) {
                boxes.push_back(PageHorizontalBox{lf, rf, false, true, {}, tf, bf});
            }
            continue;
        }
        if (blk->type != FZ_STEXT_BLOCK_TEXT) {
            continue;
        }
        for (const fz_stext_line* ln = blk->u.t.first_line; ln != nullptr; ln = ln->next) {
            QString line_text;
            for (const fz_stext_char* ch = ln->first_char; ch != nullptr; ch = ch->next) {
                if (ch->c <= 0 || ch->c > 0x10FFFF) {
                    continue;
                }
                const char32_t cp = static_cast<char32_t>(ch->c);
                if (QChar::requiresSurrogates(cp)) {
                    line_text.append(QChar(QChar::highSurrogate(cp)));
                    line_text.append(QChar(QChar::lowSurrogate(cp)));
                } else {
                    line_text.append(QChar(static_cast<char16_t>(cp)));
                }
            }
            const QString simplified = line_text.simplified();
            if (simplified.isEmpty()) {
                continue;
            }
            double x0 = static_cast<double>(ln->bbox.x0);
            double x1 = static_cast<double>(ln->bbox.x1);
            double y0 = static_cast<double>(ln->bbox.y0);
            double y1 = static_cast<double>(ln->bbox.y1);
            if (x1 <= x0 && ln->first_char != nullptr) {
                x0 = static_cast<double>(ln->first_char->origin.x);
                x1 = x0;
                for (const fz_stext_char* ch = ln->first_char; ch != nullptr; ch = ch->next) {
                    x0 = std::min(x0, static_cast<double>(ch->origin.x));
                    x1 = std::max(x1, static_cast<double>(ch->origin.x));
                }
            }
            const double lf = std::clamp((x0 - pb.x0) / page_w, 0.0, 1.0);
            const double rf = std::clamp((x1 - pb.x0) / page_w, 0.0, 1.0);
            const double tf = std::clamp((y0 - pb.y0) / page_h, 0.0, 1.0);
            const double bf = std::clamp((y1 - pb.y0) / page_h, 0.0, 1.0);
            if (rf <= lf) {
                continue;
            }
            const bool is_rotated = std::abs(ln->dir.y) > std::abs(ln->dir.x);
            boxes.push_back(PageHorizontalBox{lf, rf, is_rotated, false, simplified, tf, bf});
        }
    }

    return boxes;
}

#endif

}  // namespace mouse
