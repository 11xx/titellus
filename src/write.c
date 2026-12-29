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
#include "memory.h"
#include "sheet.h"
#include "strips.h"
#include "titellus.h"
#include "whole.h"

static const float clearly_map = 0.5F; /* the cost of a region that is one beyond doubt */

enum {
    BAND_ROWS = 128,
    MAX_DIM = 1 << 30,
    PIXELS_OF_A_CUT = 16, /* at least; so say readers */
    PLACES_OF_A_CUT = 4, /* at most, as an average over the pixels */
    MAX_PLACES = 1 << 24,
    MOST_BYTES = 64, /* for each pixel, that any one array may take; so sizes fit where addresses have 32 bits */
    SMALL_PIXELS = 1 << 16, /* below which one thread is as fast as many */
    DEFAULT_THREADS = 8,
    FIRST_THREADS = 4, /* waking more is not worth it for a page with little on it */
    LARGE_PIXELS = 1 << 23, /* enough for all threads whatever is on them */
    FULL_MARKS = 1 << 15, /* on a page that gives all threads something to do */
    ICON_PIXELS = 1 << 16, /* up to which a picture that is partly clear is taken for an icon */
    ICON_BYTES = 31, /* for 32 pixels that are not ground: letters take fewer */
    PAGE_BYTES = 2048, /* that a page may take besides */
};

/* Everything about a picture that the parts of the writer hand to each other. */
typedef struct writer {
    tit_pool *pool;
    tit_view view;
    tit_maps maps;
    tit_grid grid;
    tit_regions regions;
    tit_band *bands;
    uint32_t band_count;
    tit_words words;
    tit_matches matches;
    tit_bits front; /* the header of the file */
    bool is_ruled; /* and all of it ground */
    bool is_translucent;
    _Atomic bool failed;
} writer;

static void scan_band(void *context, uint32_t worker, uint32_t index) {
    writer *w = context;
    (void)worker;
    const tit_band *band = &w->bands[index];
    for (uint32_t y = band->first; y < band->first + band->rows; ++y) {
        uint64_t *like_left = w->maps.like_left + y * w->maps.words;
        const uint64_t *left_above = (y > band->first) ? like_left - w->maps.words : NULL;
        tit_scan_row(&w->view, y, left_above, like_left, w->maps.like_up + y * w->maps.words);
    }
}

static void ground_band(void *context, uint32_t worker, uint32_t index) {
    writer *w = context;
    (void)worker;
    const tit_band *band = &w->bands[index];
    uint64_t *scratch = tit_new(tit_ground_scratch(&w->maps, band->rows) * sizeof *scratch);
    if (scratch == NULL) {
        atomic_store(&w->failed, true);
        return;
    }
    tit_find_ground(&w->maps, band->first, band->first + band->rows, scratch);
    tit_drop(scratch);
}

static void read_band(void *context, uint32_t worker, uint32_t index) {
    writer *w = context;
    (void)worker;
    if (!tit_read_band(&w->bands[index], &w->view, &w->maps, &w->regions, &w->grid)) {
        atomic_store(&w->failed, true);
    }
}

static bool prepare(writer *w, bool may_have_grid) {
    const uint32_t height = w->view.height;
    w->maps = (tit_maps){.words = tit_row_words(w->view.width), .height = height};
    const size_t size = w->maps.words * height * sizeof(uint64_t);
    w->maps.like_left = tit_new(size);
    w->maps.like_up = tit_new(size);
    w->maps.ground = tit_new(size);
    w->band_count = (height + BAND_ROWS - 1U) / BAND_ROWS;
    w->bands = tit_new_zeroed(w->band_count, sizeof *w->bands);
    if (w->maps.like_left == NULL || w->maps.like_up == NULL || w->maps.ground == NULL || w->bands == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < w->band_count; ++i) {
        w->bands[i].first = i * BAND_ROWS;
        w->bands[i].rows = (height - i * BAND_ROWS < BAND_ROWS) ? height - i * BAND_ROWS : BAND_ROWS;
    }
    tit_pool_run(w->pool, w->band_count, scan_band, w);
    w->is_ruled = tit_is_ruled(&w->maps, w->view.width);
    if (w->is_ruled) {
        memset(w->maps.ground, UINT8_MAX, size);
        return true;
    }
    if (may_have_grid && !tit_find_grid(&w->grid, w->pool, &w->maps, &w->view)) {
        return false;
    }
    tit_pool_run(w->pool, w->band_count, ground_band, w);
    tit_lay_grid(&w->grid, &w->maps);
    const bool ok = !atomic_load(&w->failed) && tit_find_regions(&w->regions, w->pool, &w->maps, w->view.width) &&
                    tit_sort_regions(&w->regions, w->pool, &w->view);
    if (w->regions.count > 0U) {
        tit_pool_widen(w->pool);
    }
    return ok;
}

static void free_bands(writer *w) {
    for (uint32_t i = 0; w->bands != NULL && i < w->band_count; ++i) {
        tit_free_band(&w->bands[i]);
        w->bands[i] = (tit_band){.first = w->bands[i].first, .rows = w->bands[i].rows};
    }
}

/* Whether a single region covers the picture. */
static bool is_filled(const writer *w) {
    const tit_region *r = w->regions.items;
    return w->regions.count == 1U && r->width == w->view.width && r->height == w->view.height;
}

/* Of pixels that stand for others. False when memory runs out, and when there are too many for a page. */
static bool name_cells(writer *w) {
    bool fits = true;
    if (w->view.deep == NULL || atomic_load(&w->failed)) {
        return true;
    }
    const bool ok = tit_deep_name_cells(w->view.deep, w->pool, w->bands, w->band_count, &fits);
    w->words.is_tangled = ok && !fits;
    return ok && fits;
}

/* Cuts regions into strips. On a page with alpha they stay whole, so that all can tell what is around them. */
static bool fold(writer *w) {
    return w->grid.is_taken || w->is_translucent || tit_fold_regions(&w->regions, &w->maps);
}

/* Reads the rows and finds the words in them, once more where drawings turn up, unless one of these is all there is. */
static bool find_words(writer *w) {
    tit_regions drawings = {0};
    tit_pool_run(w->pool, w->band_count, read_band, w);
    size_t marks = 0;
    for (uint32_t i = 0; !atomic_load(&w->failed) && i < w->band_count; ++i) {
        marks += tit_band_marks(&w->bands[i], w->bands[i].rows);
    }
    if (marks > FULL_MARKS) {
        tit_pool_widen(w->pool);
    }
    if (!name_cells(w)) {
        return w->words.is_tangled;
    }
    bool ok = !atomic_load(&w->failed) &&
              tit_find_words(&w->words, w->pool, w->bands, w->band_count, &w->view, &w->maps, &drawings);
    if (ok && drawings.count > 0U) {
        for (uint32_t i = 0; ok && i < drawings.count; ++i) {
            ok = tit_add_region(&w->regions, &w->maps, drawings.items[i]);
        }
        tit_free_words(&w->words);
        free_bands(w);
        ok = ok && tit_sort_regions(&w->regions, w->pool, &w->view);
        if (ok && is_filled(w)) {
            w->regions.items[0].map_cost = clearly_map; /* what stands on a ground is no photograph */
        }
        ok = ok && fold(w);
        if (ok && !is_filled(w)) {
            tit_pool_run(w->pool, w->band_count, read_band, w);
            ok = name_cells(w) && !atomic_load(&w->failed) &&
                 tit_find_words(&w->words, w->pool, w->bands, w->band_count, &w->view, &w->maps, NULL);
        }
    }
    tit_drop(drawings.items);
    return ok;
}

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
        tit_matcher *m = tit_find_pieces(&w->matches, w->pool, &w->words, &w->regions, &w->grid);
        ok = m != NULL;
        if (ok && w->matches.piece_count > 0U) {
            ok = tit_add_sheets(&p->sheets, &p->patches, w->pool, &w->words, &w->matches, m, p->has_alpha);
        }
        tit_free_matcher(m);
    } else if (index == LAYER_JOB) {
        ok = tit_code_layer(&p->layer, w->pool, &w->view, w->bands, w->band_count, &w->words, p->has_alpha);
    } else if (p->has_alpha) {
        ok = tit_code_alpha(&p->alpha, w->pool, &w->view);
    }
    if (!ok) {
        atomic_store(&w->failed, true);
    }
}

/* Whether readers take as many patches, which they allow by the pixels of the frame. */
static bool has_few_patches(const writer *w) {
    const uint64_t cuts = (uint64_t)w->view.width * w->view.height / PIXELS_OF_A_CUT;
    return w->matches.cut_count <= cuts && w->matches.place_count <= cuts * PLACES_OF_A_CUT &&
           w->matches.place_count <= MAX_PLACES;
}

/* The whole picture in one frame. Without a region that is sorted already, or with alpha, this sorts it. */
static bool put_whole(writer *w, tit_file *file, const tit_region *sorted, bool has_alpha, bool is_icon) {
    tit_region all = {.width = w->view.width, .height = w->view.height};
    w->view.ignored = has_alpha ? 0U : w->view.ignored;
    if (sorted != NULL && !has_alpha) {
        all = *sorted;
    } else if (!tit_sort_region(&all, &w->view)) {
        return false;
    }
    return tit_add_whole(file, w->pool, &w->view, &all, has_alpha, is_icon);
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
    const uint32_t padding = (uint32_t)(w->maps.words * 64U - w->view.width); /* bits behind each row */
    uint64_t marks = 0;
    uint64_t in_regions = 0;
    uint64_t clear = 0;
    for (size_t i = 0; i < w->maps.words * w->maps.height; ++i) {
        const uint64_t seen = ~UINT64_C(0) >> (((i + 1U) % w->maps.words == 0U) ? padding : 0U);
        marks += (uint64_t)__builtin_popcountll(~w->maps.ground[i] & seen);
    }
    for (uint32_t i = 0; i < w->regions.count; ++i) {
        in_regions += (uint64_t)w->regions.items[i].width * w->regions.items[i].height;
        clear += count_clear(&w->view, &w->regions.items[i]);
    }
    const bool is_costly = size > marks / 32U * ICON_BYTES + PAGE_BYTES;
    return clear > in_regions / 8U || (is_costly && in_regions <= marks / 2U);
}

static bool put_picture(writer *w, tit_file *file, bool has_alpha) {
    picture_work p = {.w = w, .has_alpha = has_alpha};
    bool ok = true;
    if (!w->words.is_tangled) {
        tit_pool_run(w->pool, JOBS, do_job, &p);
        ok = !atomic_load(&w->failed);
    }
    p.sheets.is_wide = p.sheets.is_wide || p.layer.is_wide;
    if (ok && (w->words.is_tangled || !p.layer.fits || p.sheets.is_refused || !has_few_patches(w))) {
        return put_whole(w, file, NULL, has_alpha, false);
    }
    ok = ok && (!has_alpha || tit_add_indexed(&p.sheets, &p.alpha, NULL));
    tit_count_frame(&p.sheets, w->view.width, w->view.height);
    tit_format format = *w->view.format;
    format.has_alpha = has_alpha;
    ok = ok && tit_put_file_header(&w->front, w->pool, w->view.width, w->view.height, &format, &p.sheets) &&
         tit_add_bits(file, &w->front) && tit_add_parts(file, p.sheets.parts, p.sheets.count) &&
         tit_add_indexed(file, &p.layer, (w->matches.place_count > 0U) ? &p.patches : NULL);
    const size_t size = ok ? tit_file_size(file) : 0U;
    const bool is_table = w->is_ruled && tit_file_size(&p.sheets) < size / 2U; /* its rules cost more than alpha */
    if (ok && has_alpha && !is_table && is_like_icon(w, size)) {
        tit_file whole = {0};
        ok = put_whole(w, &whole, NULL, true, false);
        *file = (ok && tit_file_size(&whole) < tit_file_size(file)) ? whole : *file;
    }
    return ok;
}

static void forget_page(writer *w) {
    tit_free_words(&w->words);
    free_bands(w);
    tit_drop(w->bands);
    tit_drop(w->maps.like_left);
    tit_drop(w->maps.like_up);
    tit_drop(w->maps.ground);
    tit_drop(w->regions.items);
    w->regions = (tit_regions){0};
    tit_free_grid(&w->grid);
}

/* Finds what is on a page. Where a grid is in the way of a region, all begins anew without it. */
static bool read_page(writer *w, bool may_have_grid) {
    bool ok = prepare(w, may_have_grid) && fold(w) && (is_filled(w) || find_words(w));
    if (ok && tit_grid_is_covered(&w->grid, &w->regions)) {
        forget_page(w);
        ok = prepare(w, false) && fold(w) && (is_filled(w) || find_words(w));
    }
    return ok && tit_add_strips(&w->grid, &w->words);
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
    return tit_add_whole(file, w->pool, &w->view, &all, has_alpha, false);
}

static bool put_all(writer *w, bool has_alpha, tit_file *file) {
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
        return put_whole(w, file, NULL, true, false);
    }
    bool is_icon = false; /* which is folded, and that is only done with pixels that are the caller's */
    if (translucent && v->deep == NULL && !tit_is_icon(v, &is_icon)) {
        return false;
    }
    w->is_translucent = translucent;
    w->view.ignored = 0xFF000000U; /* alpha is written apart from the page */
    bool is_photo = false;
    if (!tit_is_all_photo(v, &is_photo)) {
        return false;
    }
    if (is_photo) {
        return put_photo(w, translucent, file);
    }
    if (is_icon) {
        return put_whole(w, file, NULL, true, true);
    }
    if (!read_page(w, !translucent)) {
        return false;
    }
    return is_filled(w) ? put_whole(w, file, w->regions.items, translucent, false) : put_picture(w, file, translucent);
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

titellus_status titellus_write(const titellus_picture *picture, const titellus_options *options, uint8_t **file,
                               size_t *size) {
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
    };
    uint32_t threads = (options != NULL) ? options->threads : 0U;
    if (threads == 0U) {
        threads = ((uint64_t)picture->width * picture->height < SMALL_PIXELS) ? 1U : DEFAULT_THREADS;
    }
    w.pool = tit_pool_open(threads, FIRST_THREADS, NULL);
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
    const size_t stride = (size_t)rows->width * tit_layout_bytes(rows->layout);
    uint8_t *pixels = malloc(stride * rows->height);
    uint8_t *file = NULL;
    size_t size = 0;
    if (pixels == NULL) {
        return TITELLUS_NO_MEMORY;
    }
    status = read_rows(rows, options, pixels, stride);
    if (status == TITELLUS_OK) {
        const titellus_picture picture = {
            .pixels = pixels,
            .stride = stride,
            .width = rows->width,
            .height = rows->height,
            .layout = rows->layout,
            .bits = rows->bits,
            .is_multiplied = rows->is_multiplied,
            .colour = rows->colour,
        };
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
