#include <float.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "alpha.h"
#include "deep.h"
#include "drawing.h"
#include "folds.h"
#include "format.h"
#include "ground.h"
#include "layer.h"
#include "layout.h"
#include "learned.h"
#include "long.h"
#include "memory.h"
#include "page.h"
#include "sheet.h"
#include "store.h"
#include "titellus.h"
#include "whole.h"
#include "write.h"

enum {
    BAND_ROWS = 128,
    MAX_DIM = 1 << 30,
    MOST_BYTES = 64, /* for each pixel, that any one array may take; so sizes fit where addresses have 32 bits */
    SMALL_PIXELS = 1 << 16, /* below which one thread is as fast as many */
    DEFAULT_THREADS = 8,
    FIRST_THREADS = 6, /* waking more is not worth it for a page with little on it */
    LARGE_PIXELS = 1 << 23, /* enough for all threads whatever is on them */
    ICON_PIXELS = 1 << 16, /* up to which a picture that is partly clear is taken for an icon */
    ICON_BYTES = 29, /* for 32 pixels that are not ground: letters take fewer */
    PAGE_BYTES = 2048, /* that a page may take besides */
    TWO_WAY_PIXELS = 1 << 20, /* up to which an opaque page may be written in one piece too */
    PIXELS_OF_A_RAMP = 4, /* for each byte, at least, of a photograph that is nothing but smooth */
    PIXELS_OF_A_BYTE = 48, /* from which on a page is written so well that nothing takes less */
};

/*
 * How many pixels of a picture have to be unlike their neighbours for it to take no less as a page, whatever they are
 * and where they are clearly a photograph.
 */
static const float MOSTLY_UNEVEN = 0.35F;
static const float UNEVEN_PHOTO = 0.25F;
/* The cost of a region from which on drawings hardly ever take less than photographs. */
static const float SURELY_PHOTO = 1.65F;
/* What one piece has to take by its estimate, as a share of a page, to be tried. */
static const float WHOLE_SHARE = 0.82F;

/* Everything about a picture that the parts of the writer hand to each other. */
typedef struct writer {
    tit_pool *pool;
    tit_view view;
    tit_page page;
    tit_matches matches;
    tit_bits front; /* the header of the file */
    bool is_doubtful; /* whether an estimate says little, so that one piece is tried whatever a page takes */
    tit_region all; /* the whole picture, sorted where it is estimated, */
    tit_estimate whole; /* and what it takes in one piece, if it is opaque and not large */
    _Atomic bool failed;
} writer;

enum {
    PATCHES_JOB, /* and the sheets that they are cut from */
    LAYER_JOB,
    ALPHA_JOB,
    JOBS,
};

/* What a picture with words is put together from. */
typedef struct picture_work {
    writer *w;
    tit_file sheets;
    tit_bits patches;
    tit_indexed_code layer;
    tit_indexed_code alpha;
    bool has_alpha;
} picture_work;

static void do_job(void *context, uint32_t worker, uint32_t index) {
    picture_work *p = context;
    writer *w = p->w;
    (void)worker;
    bool ok = true;
    if (index == PATCHES_JOB) {
        tit_matcher *m = tit_find_pieces(&w->matches, w->pool, &w->page.words, &w->page.regions, &w->page.grid);
        ok = m != NULL;
        if (ok && w->matches.piece_count > 0U) {
            ok = tit_add_sheets(&p->sheets, &p->patches, w->pool, &w->page.words, &w->matches, m, p->has_alpha);
        }
        tit_free_matcher(m);
    } else if (index == LAYER_JOB) {
        ok = tit_code_layer(&p->layer, w->pool, &w->view, w->page.bands, w->page.band_count, &w->page.words,
                            p->has_alpha);
    } else if (p->has_alpha) {
        ok = tit_code_alpha(&p->alpha, w->pool, &w->view);
    }
    if (!ok) {
        atomic_store(&w->failed, true);
    }
}

/* The whole picture in one frame. Without a region that is sorted already, or with alpha, this sorts it. */
static bool put_whole(writer *w, tit_file *file, const tit_region *sorted, bool has_alpha, tit_whole_way way) {
    tit_region all = {.width = w->view.width, .height = w->view.height};
    w->view.ignored = has_alpha ? 0U : w->view.ignored;
    if (sorted != NULL && !has_alpha) {
        all = *sorted;
    } else if (!tit_sort_region(&all, &w->view)) {
        return false;
    }
    return tit_add_whole(file, w->pool, &w->view, &all, has_alpha, way);
}

/* How many pixels of a region are not opaque. */
static uint64_t count_clear(const tit_view *v, const tit_region *r) {
    uint64_t count = 0;
    for (uint32_t y = r->y; y < r->y + r->height; ++y) {
        const uint8_t *alpha = v->pixels + y * v->stride + (size_t)r->x * v->bytes + 3U;
        for (uint32_t x = 0; x < r->width; ++x) {
            count += (alpha[(size_t)x * v->bytes] != UINT8_MAX) ? 1U : 0U;
        }
    }
    return count;
}

/*
 * Whether what stands on the ground is more likely an icon than letters, smooth and different everywhere, by the size
 * of the page that was made of it. A photograph on a page may be so too, but is opaque.
 */
static bool is_like_icon(const writer *w, uint64_t size) {
    const uint32_t padding = (uint32_t)(w->page.maps.words * 64U - w->view.width); /* bits behind each row */
    uint64_t marks = 0;
    uint64_t in_regions = 0;
    uint64_t clear = 0;
    for (size_t i = 0; i < w->page.maps.words * w->page.maps.height; ++i) {
        const uint64_t seen = ~UINT64_C(0) >> (((i + 1U) % w->page.maps.words == 0U) ? padding : 0U);
        marks += (uint64_t)__builtin_popcountll(~w->page.maps.ground[i] & seen);
    }
    for (uint32_t i = 0; i < w->page.regions.count; ++i) {
        in_regions += (uint64_t)w->page.regions.items[i].width * w->page.regions.items[i].height;
        clear += count_clear(&w->view, &w->page.regions.items[i]);
    }
    const bool is_costly = size > marks / 32U * ICON_BYTES + PAGE_BYTES;
    return clear > in_regions / 8U || (is_costly && in_regions <= marks / 2U);
}

/* Whether a picture that takes so many bytes as a page, some of them for its sheets, may take less in one piece. */
static bool may_be_whole(const writer *w, bool has_alpha, uint64_t sheets, uint64_t size) {
    const uint64_t area = (uint64_t)w->view.width * w->view.height;
    if (!has_alpha) {
        const bool is_likely = w->is_doubtful || w->whole.bytes < WHOLE_SHARE * (float)size;
        return area <= TWO_WAY_PIXELS && size > area / PIXELS_OF_A_BYTE && is_likely;
    }
    const bool is_table = w->page.is_ruled && sheets < size / 2U; /* its rules cost more than alpha */
    return !is_table && is_like_icon(w, size);
}

/* Puts an opaque picture that has been estimated in one piece. */
static bool put_estimated(writer *w, tit_file *file) {
    const float surely_map = 0.5F;
    const float surely_drawing = 1.05F; /* the cost of a region up to which photographs never take less, */
    const float least_repeats = 8.0F; /* of a colour, without which drawings take no less, */
    const float surely_repeated = 48.0F; /* while photographs do not when they are used so often */
    tit_region all = w->all;
    if (all.map_cost >= surely_drawing && w->whole.repeats < least_repeats) {
        all.map_cost = FLT_MAX;
    }
    const bool is_open = all.map_cost >= surely_drawing && all.map_cost < SURELY_PHOTO;
    if (is_open && w->whole.repeats >= surely_repeated) {
        all.map_cost = surely_map;
        return put_whole(w, file, &all, false, TIT_WHOLE_BY_COST);
    }
    return put_whole(w, file, &all, false, is_open ? TIT_WHOLE_BOTH : TIT_WHOLE_BY_COST);
}

/* Puts the picture in one piece where that takes less than the file. */
static bool try_whole(writer *w, tit_file *file, bool has_alpha) {
    tit_file whole = {0};
    if (!(has_alpha ? put_whole(w, &whole, NULL, true, TIT_WHOLE_BY_COST) : put_estimated(w, &whole))) {
        return false;
    }
    *file = (tit_file_size(&whole) < tit_file_size(file)) ? whole : *file;
    return true;
}

static bool put_picture(writer *w, tit_file *file, bool has_alpha) {
    picture_work p = {.w = w, .has_alpha = has_alpha};
    bool ok = true;
    if (!w->page.words.is_tangled) {
        tit_pool_run(w->pool, JOBS, do_job, &p);
        ok = !atomic_load(&w->failed);
    }
    p.sheets.is_wide = p.sheets.is_wide || p.layer.is_wide;
    if (ok && (w->page.words.is_tangled || !p.layer.fits || p.sheets.is_refused ||
               !tit_fits_patches(&w->view, w->matches.cut_count, w->matches.place_count))) {
        return w->is_doubtful ? put_estimated(w, file) : put_whole(w, file, NULL, has_alpha, TIT_WHOLE_BY_COST);
    }
    ok = ok && (!has_alpha || tit_add_indexed(&p.sheets, &p.alpha, NULL));
    tit_count_frame(&p.sheets, w->view.width, w->view.height);
    tit_format format = *w->view.format;
    format.has_alpha = has_alpha;
    ok = ok && tit_put_file_header(&w->front, w->pool, w->view.width, w->view.height, &format, &p.sheets) &&
         tit_add_bits(file, &w->front) && tit_add_parts(file, p.sheets.parts, p.sheets.count) &&
         tit_add_indexed(file, &p.layer, (w->matches.place_count > 0U) ? &p.patches : NULL);
    if (ok && may_be_whole(w, has_alpha, tit_file_size(&p.sheets), tit_file_size(file))) {
        return try_whole(w, file, has_alpha);
    }
    return ok;
}

static titellus_status check_size(uint32_t width, uint32_t height, titellus_layout layout) {
    if (width == 0U || height == 0U || !tit_is_layout(layout)) {
        return TITELLUS_BAD_ARGUMENT;
    }
    /* A frame as large as the picture has no smaller groups than these. */
    const bool fits = width <= MAX_DIM && height <= MAX_DIM &&
                      tit_section_count(width, height, TIT_DRAWING_GROUP) <= TIT_MAX_SECTIONS;
    const bool can_count = (uint64_t)width * height <= SIZE_MAX / MOST_BYTES;
    return (fits && can_count) ? TITELLUS_OK : TITELLUS_TOO_LARGE;
}

/* What the pixels stand for is only looked for in what is no photograph at first sight. */
static bool prepare_deep(writer *w, bool *is_photo) {
    tit_deep *deep = w->view.deep;
    bool fits = true;
    const bool ok = tit_is_all_photo(&w->view, is_photo) && (*is_photo || tit_deep_name_colours(deep, w->pool, &fits));
    *is_photo = *is_photo || !fits;
    return ok;
}

static bool put_photo(writer *w, bool has_alpha, tit_file *file) {
    const tit_region all = {.width = w->view.width, .height = w->view.height, .map_cost = FLT_MAX};
    tit_pool_widen(w->pool);
    w->view.ignored = has_alpha ? 0U : UINT32_C(0xFF000000);
    const uint64_t area = (uint64_t)w->view.width * w->view.height;
    if (area > TWO_WAY_PIXELS) {
        return tit_add_whole(file, w->pool, &w->view, &all, has_alpha, TIT_WHOLE_BY_COST);
    }
    /* One that is not large is written in half the time, and most photographs take up to a tenth more bytes then. */
    tit_file slower = {0};
    if (!tit_add_whole(file, w->pool, &w->view, &all, has_alpha, TIT_WHOLE_HURRIED)) {
        return false;
    }
    /* Smooth ramps would take several times as many, so the usual way is tried, too. */
    if (tit_file_size(file) >= area / PIXELS_OF_A_RAMP) {
        return true;
    }
    if (!tit_add_whole(&slower, w->pool, &w->view, &all, has_alpha, TIT_WHOLE_BY_COST)) {
        return false;
    }
    *file = (tit_file_size(&slower) < tit_file_size(file)) ? slower : *file;
    return true;
}

static bool put_small(writer *w, bool has_alpha, tit_file *file, bool *repeats) {
    const bool is_translucent = has_alpha && !tit_is_opaque(w->pool, &w->view);
    const tit_frame frame = {
        .kind = TIT_FRAME_PICTURE,
        .width = w->view.width,
        .height = w->view.height,
        .has_alpha = is_translucent,
    };
    tit_format format = *w->view.format;
    format.has_alpha = is_translucent;
    w->view.ignored = is_translucent ? 0U : UINT32_C(0xFF000000);
    tit_file frames = {0};
    tit_bits front = {0};
    return tit_add_learned(&frames, w->pool, &w->view, &frame, repeats) &&
           tit_put_file_header(&front, w->pool, w->view.width, w->view.height, &format, &frames) &&
           tit_add_bits(file, &front) && tit_add_parts(file, frames.parts, frames.count);
}

static bool put_large(writer *w, bool has_alpha, tit_file *file) {
    const tit_view *v = &w->view;
    if ((uint64_t)v->width * v->height > LARGE_PIXELS) {
        tit_pool_widen(w->pool);
    }
    if (v->deep != NULL) {
        bool is_photo = false;
        has_alpha = has_alpha && !v->deep->is_opaque;
        w->view.ignored = has_alpha ? 0U : UINT32_C(0xFF000000);
        if (!prepare_deep(w, &is_photo)) {
            return false;
        }
        if (is_photo) {
            return put_photo(w, has_alpha, file);
        }
    }
    const bool translucent = has_alpha && !tit_is_opaque(w->pool, v);
    if (translucent && (uint64_t)v->width * v->height <= ICON_PIXELS) {
        return put_whole(w, file, NULL, true, TIT_WHOLE_BY_COST);
    }
    bool is_icon = false; /* which is folded, and that is only done with pixels that are the caller's */
    if (translucent && v->deep == NULL && !tit_is_icon(w->pool, v, &is_icon)) {
        return false;
    }
    w->view.ignored = 0xFF000000U; /* alpha is written apart from the page */
    bool is_photo = false;
    if (!tit_is_all_photo(v, &is_photo)) {
        return false;
    }
    if (is_photo) {
        return put_photo(w, translucent, file);
    }
    if (is_icon) {
        return put_whole(w, file, NULL, true, TIT_WHOLE_ICON);
    }
    if (!translucent && (uint64_t)v->width * v->height <= TWO_WAY_PIXELS) {
        if (!tit_estimate_region(&w->all, v, &w->whole)) {
            return false;
        }
        if (w->whole.uneven >= ((w->all.map_cost < SURELY_PHOTO) ? MOSTLY_UNEVEN : UNEVEN_PHOTO)) {
            if (!tit_repeats_itself(w->pool, v, &w->is_doubtful)) {
                return false;
            }
            if (!w->is_doubtful) {
                return put_estimated(w, file);
            }
        }
        w->is_doubtful = w->is_doubtful || v->height == 1U; /* a sample takes two rows */
    }
    w->page.pool = w->pool;
    w->page.view = w->view;
    w->page.is_translucent = translucent;
    if (!tit_read_page(&w->page, !translucent)) {
        return false;
    }
    if (!tit_page_is_filled(&w->page)) {
        return put_picture(w, file, translucent);
    }
    return w->is_doubtful ? put_estimated(w, file)
                          : put_whole(w, file, w->page.regions.items, translucent, TIT_WHOLE_BY_COST);
}

static bool put_all(writer *w, bool has_alpha, tit_file *file) {
    if (w->view.deep != NULL || !tit_is_for_learning(w->view.width, w->view.height)) {
        return put_large(w, has_alpha, file);
    }
    const uint32_t ignored = w->view.ignored;
    bool repeats = false;
    bool ok = put_small(w, has_alpha, file, &repeats);
    if (ok && repeats) {
        tit_file copied = {0};
        w->view.ignored = ignored;
        ok = put_large(w, has_alpha, &copied);
        *file = (tit_file_size(&copied) < tit_file_size(file)) ? copied : *file;
    }
    return ok;
}

/* A file that grows in memory. */
typedef struct grown_file {
    uint8_t *data;
    size_t size;
    size_t capacity;
} grown_file;

static bool grow_file(void *context, const uint8_t *data, size_t size) {
    grown_file *f = context;
    if (size > f->capacity - f->size) {
        const size_t larger = f->capacity + f->capacity / 2U + size;
        uint8_t *grown = realloc(f->data, larger);
        if (grown == NULL) {
            return false;
        }
        f->data = grown;
        f->capacity = larger;
    }
    memcpy(f->data + f->size, data, size);
    f->size += size;
    return true;
}

static titellus_status write_in_slices(const tit_view *view, bool has_alpha, const titellus_options *options,
                                       uint32_t threads, uint8_t **file, size_t *size) {
    grown_file f = {0};
    const titellus_sink sink = {.write = grow_file, .context = &f};
    const tit_long page = {
        .view = *view, .has_alpha = has_alpha, .threads = threads, .options = options, .sink = &sink};
    const titellus_status status = tit_write_long(&page);
    if (status != TITELLUS_OK) {
        free(f.data);
        return (status == TITELLUS_SINK_FAILED) ? TITELLUS_NO_MEMORY : status;
    }
    *file = f.data;
    *size = f.size;
    return TITELLUS_OK;
}

/* What the header will say. False when it cannot, or when the bits do not go with the layout. */
static bool describe(const titellus_picture *picture, tit_format *format) {
    const uint32_t most = tit_layout_is_wide(picture->layout) ? 16U : 8U;
    *format = (tit_format){
        .bits = (picture->bits != 0U) ? picture->bits : most,
        .is_grey = tit_layout_is_grey(picture->layout),
        .is_multiplied = picture->is_multiplied,
        .colour = {.primaries = TIT_SRGB_PRIMARIES, .transfer = TIT_SRGB_TRANSFER},
    };
    if (picture->colour != NULL) {
        format->colour = *picture->colour;
    }
    return format->bits >= 8U && format->bits <= most && tit_format_is_sound(format);
}

/* Makes something that pages can be found in of a picture that is not of the usual kind. False without memory. */
static bool open_deep(writer *w, tit_deep *deep, const titellus_picture *picture, bool *is_sound) {
    if (!tit_deep_open(deep, w->pool, picture, w->view.format->bits, is_sound)) {
        return false;
    }
    w->view.pixels = (const uint8_t *)deep->stand_in;
    w->view.stride = (size_t)picture->width * sizeof *deep->stand_in;
    w->view.bytes = sizeof *deep->stand_in;
    w->view.is_swapped = false;
    w->view.deep = deep;
    return true;
}

uint32_t tit_write_threads(const titellus_options *options, uint32_t width, uint32_t height) {
    const uint32_t threads = (options != NULL) ? options->threads : 0U;
    return (threads != 0U) ? threads : ((uint64_t)width * height < SMALL_PIXELS) ? 1U : DEFAULT_THREADS;
}

titellus_status tit_write_from_heap(const titellus_picture *picture, const titellus_options *options, tit_heap *heap,
                                    uint8_t **file, size_t *size) {
    const titellus_status status = check_size(picture->width, picture->height, picture->layout);
    tit_format format;
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t bytes = tit_layout_bytes(picture->layout);
    if (picture->stride / bytes < picture->width || !describe(picture, &format)) {
        return TITELLUS_BAD_ARGUMENT;
    }
    writer w = {
        .view = {.pixels = picture->pixels,
                 .stride = picture->stride,
                 .width = picture->width,
                 .height = picture->height,
                 .bytes = bytes,
                 .is_swapped = tit_layout_is_swapped(picture->layout),
                 .format = &format},
        .all = {.width = picture->width, .height = picture->height},
    };
    const uint32_t threads = tit_write_threads(options, picture->width, picture->height);
    if (tit_layout_is_usual(picture->layout) && tit_is_long(picture->width, picture->height, options)) {
        return write_in_slices(&w.view, tit_layout_has_alpha(picture->layout), options, threads, file, size);
    }
    const bool is_short = tit_is_for_learning(picture->width, picture->height); /* than a thread takes to start */
    w.pool = tit_pool_open(is_short ? 1U : threads, FIRST_THREADS, heap);
    if (w.pool == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    if (options != NULL) {
        tit_pool_watch(w.pool, options->cancelled, options->cancel_context);
    }
    tit_deep deep;
    bool is_sound = true;
    bool ok = tit_layout_is_usual(picture->layout) || open_deep(&w, &deep, picture, &is_sound);
    tit_file parts = {0};
    ok = ok && is_sound && put_all(&w, tit_layout_has_alpha(picture->layout), &parts);
    size_t joined_size = 0;
    uint8_t *joined = ok ? tit_join_file(w.pool, &parts, &joined_size) : NULL;
    const bool stopped = tit_pool_is_stopped(w.pool);
    tit_pool_close(w.pool); /* and with it all other memory */
    if (joined == NULL || stopped) {
        free(joined);
        return stopped ? TITELLUS_CANCELLED : is_sound ? TITELLUS_NO_MEMORY : TITELLUS_BAD_ARGUMENT;
    }
    *file = joined;
    *size = joined_size;
    return TITELLUS_OK;
}

titellus_status titellus_write(const titellus_picture *picture, const titellus_options *options, uint8_t **file,
                               size_t *size) {
    if (options == NULL || options->store == NULL) {
        return tit_write_from_heap(picture, options, NULL, file, size);
    }
    tit_heap *heap = tit_store_heap(options->store);
    tit_heap_worker *former = tit_heap_enter(heap, 0U);
    const titellus_status status = tit_write_from_heap(picture, options, heap, file, size);
    tit_heap_leave(former);
    tit_heap_renew(heap);
    return status;
}

static titellus_status read_rows(const titellus_rows *rows, const titellus_options *options, uint8_t *pixels,
                                 size_t stride) {
    for (uint32_t y = 0; y < rows->height; y += BAND_ROWS) {
        if (options != NULL && options->cancelled != NULL && options->cancelled(options->cancel_context)) {
            return TITELLUS_CANCELLED;
        }
        const uint32_t count = (rows->height - y < BAND_ROWS) ? rows->height - y : BAND_ROWS;
        if (!rows->read(rows->context, y, count, pixels + y * stride, stride)) {
            return TITELLUS_SOURCE_FAILED;
        }
    }
    return TITELLUS_OK;
}

titellus_status titellus_write_rows(const titellus_rows *rows, const titellus_options *options,
                                    const titellus_sink *sink) {
    titellus_status status = check_size(rows->width, rows->height, rows->layout);
    if (status != TITELLUS_OK) {
        return status;
    }
    const uint32_t bytes = tit_layout_bytes(rows->layout);
    const size_t stride = (size_t)rows->width * bytes;
    titellus_picture picture = {
        .stride = stride,
        .width = rows->width,
        .height = rows->height,
        .layout = rows->layout,
        .bits = rows->bits,
        .is_multiplied = rows->is_multiplied,
        .colour = rows->colour,
    };
    tit_format format;
    if (!describe(&picture, &format)) {
        return TITELLUS_BAD_ARGUMENT;
    }
    if (tit_layout_is_usual(rows->layout) && tit_is_long(rows->width, rows->height, options)) {
        const uint32_t threads = (options != NULL) ? options->threads : 0U;
        const tit_long page = {
            .rows = rows,
            .view = {.width = rows->width,
                     .height = rows->height,
                     .bytes = bytes,
                     .is_swapped = tit_layout_is_swapped(rows->layout),
                     .format = &format},
            .has_alpha = tit_layout_has_alpha(rows->layout),
            .threads = (threads != 0U) ? threads : DEFAULT_THREADS,
            .options = options,
            .sink = sink,
        };
        return tit_write_long(&page);
    }
    uint8_t *pixels = malloc(stride * rows->height);
    uint8_t *file = NULL;
    size_t size = 0;
    if (pixels == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    status = read_rows(rows, options, pixels, stride);
    if (status == TITELLUS_OK) {
        picture.pixels = pixels;
        status = titellus_write(&picture, options, &file, &size);
    }
    free(pixels);
    if (status == TITELLUS_OK && !sink->write(sink->context, file, size)) {
        status = TITELLUS_SINK_FAILED;
    }
    titellus_free(file);
    return status;
}

void titellus_free(void *memory) {
    free(memory);
}
