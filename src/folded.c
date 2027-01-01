#include "folded.h"

#include <stdatomic.h>
#include <string.h>

#include "colours.h"
#include "folds.h"
#include "memory.h"
#include "patches.h"
#include "photo.h"
#include "rows.h"
#include "steps.h"

enum {
    BAND_ROWS = 128,
    CHANNELS = 4,
    PIXELS_OF_A_PATCH = 16, /* of the picture, at least; so say readers */
};

typedef struct folded {
    const tit_view *view;
    tit_pool *pool;
    tit_maps maps;
    tit_regions strips;
    tit_band *bands;
    uint32_t band_count;
    tit_spot *corners; /* of the strips on the sheet */
    uint8_t *pixels; /* of the sheet */
    tit_view sheet;
    tit_grid no_grid;
    _Atomic bool failed;
} folded;

static void scan_band(void *context, uint32_t worker, uint32_t index) {
    folded *f = context;
    (void)worker;
    const tit_band *band = &f->bands[index];
    for (uint32_t y = band->first; y < band->first + band->rows; ++y) {
        uint64_t *like_left = f->maps.like_left + y * f->maps.words;
        const uint64_t *left_above = (y > band->first) ? like_left - f->maps.words : NULL;
        tit_scan_row(f->view, y, left_above, like_left, f->maps.like_up + y * f->maps.words);
    }
}

static void read_band(void *context, uint32_t worker, uint32_t index) {
    folded *f = context;
    (void)worker;
    if (!tit_read_band(&f->bands[index], f->view, &f->maps, &f->strips, &f->no_grid)) {
        atomic_store(&f->failed, true);
    }
}

/* Cuts the picture into strips and what is even. */
static bool cut(folded *f) {
    const tit_view *v = f->view;
    f->maps = (tit_maps){.words = tit_row_words(v->width), .height = v->height};
    const size_t size = f->maps.words * v->height * sizeof(uint64_t);
    f->maps.like_left = tit_new(size);
    f->maps.like_up = tit_new(size);
    f->maps.ground = tit_new(size);
    f->band_count = (v->height + BAND_ROWS - 1U) / BAND_ROWS;
    f->bands = tit_new_zeroed(f->band_count, sizeof *f->bands);
    f->strips.items = tit_new(sizeof *f->strips.items);
    if (f->maps.like_left == NULL || f->maps.like_up == NULL || f->maps.ground == NULL || f->bands == NULL ||
        f->strips.items == NULL) {
        return false;
    }
    f->strips.capacity = 1;
    f->strips.count = 1;
    f->strips.items[0] = (tit_region){.width = v->width, .height = v->height};
    for (uint32_t i = 0; i < f->band_count; ++i) {
        const uint32_t first = i * BAND_ROWS;
        f->bands[i].first = first;
        f->bands[i].rows = (v->height - first < BAND_ROWS) ? v->height - first : BAND_ROWS;
    }
    tit_pool_run(f->pool, f->band_count, scan_band, f);
    return tit_fold_regions(&f->strips, &f->maps);
}

/* Finds a place for each strip, one shelf below the other, and copies its pixels there. */
static bool fill_sheet(folded *f) {
    const uint32_t bytes = f->view->bytes;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t shelf = 0;
    f->sheet = *f->view;
    f->sheet.width = 0;
    f->corners = tit_new((f->strips.count + 1U) * sizeof *f->corners);
    if (f->corners == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < f->strips.count; ++i) {
        const tit_region *r = &f->strips.items[i];
        if (x + r->width > TIT_FOLD_WIDTH) {
            x = 0;
            y += shelf;
            shelf = 0;
        }
        f->corners[i] = (tit_spot){.x = x, .y = y};
        x += r->width;
        f->sheet.width = (x > f->sheet.width) ? x : f->sheet.width;
        shelf = (r->height > shelf) ? r->height : shelf;
    }
    f->sheet.height = y + shelf;
    f->sheet.stride = (size_t)f->sheet.width * bytes;
    f->pixels = tit_new_zeroed(f->sheet.height, f->sheet.stride);
    f->sheet.pixels = f->pixels;
    for (uint32_t i = 0; f->pixels != NULL && i < f->strips.count; ++i) {
        const tit_region *r = &f->strips.items[i];
        uint8_t *to = f->pixels + f->corners[i].y * f->sheet.stride + (size_t)f->corners[i].x * bytes;
        const uint8_t *from = f->view->pixels + r->y * f->view->stride + (size_t)r->x * bytes;
        for (uint32_t row = 0; row < r->height; ++row) {
            memcpy(to + row * f->sheet.stride, from + row * f->view->stride, (size_t)r->width * bytes);
        }
    }
    return f->pixels != NULL;
}

static bool add_sheet(tit_file *file, const folded *f, tit_photo_pace pace) {
    const tit_pixels pixels = {
        .view = &f->sheet,
        .width = f->sheet.width,
        .height = f->sheet.height,
        .has_alpha = true,
        .pace = pace,
    };
    tit_photo photo = {0};
    const uint32_t group_dim = tit_photo_group_dim(&pixels);
    if (!tit_photo_code(&photo, f->pool, &pixels, group_dim)) {
        return false;
    }
    const tit_frame frame = {
        .kind = TIT_FRAME_SHEET,
        .width = f->sheet.width,
        .height = f->sheet.height,
        .group_dim = group_dim,
        .has_alpha = true,
        .shared = photo.shared,
        .groups = photo.groups,
    };
    return tit_add_frame(file, &frame);
}

static bool put_patches(tit_bits *out, const folded *f) {
    const uint32_t count = f->strips.count;
    tit_patch *patches = tit_new((count + 1U) * sizeof *patches);
    tit_spot *spots = tit_new((count + 1U) * sizeof *spots);
    bool ok = patches != NULL && spots != NULL;
    for (uint32_t i = 0; ok && i < count; ++i) {
        const tit_region *r = &f->strips.items[i];
        patches[i] = (tit_patch){
            .x = f->corners[i].x,
            .y = f->corners[i].y,
            .width = r->width,
            .height = r->height,
            .first = i,
            .count = 1U,
        };
        spots[i] = (tit_spot){.x = r->x, .y = r->y};
    }
    ok = ok && tit_put_patches(out, f->pool, patches, count, spots, TIT_PATCH_ADD_ALPHA);
    tit_drop(patches);
    tit_drop(spots);
    return ok;
}

/* Numbers the colours of the ground, the most used ones first. */
static int32_t *number_colours(folded *f, uint32_t *count) {
    tit_colours colours = {0};
    uint32_t *rank = NULL;
    int32_t *palette = NULL;
    bool ok = tit_colours_open(&colours);
    for (uint32_t b = 0; ok && b < f->band_count; ++b) {
        tit_band *band = &f->bands[b];
        for (uint32_t i = 0; ok && i < band->step_ends[band->rows - 1U]; ++i) {
            band->steps[i].colour = tit_colours_add(&colours, band->steps[i].colour, 1U);
            ok = band->steps[i].colour != UINT32_MAX;
        }
    }
    *count = colours.count;
    if (ok) {
        rank = tit_new((colours.count + 1U) * sizeof *rank);
        palette = tit_new((size_t)colours.count * CHANNELS * sizeof *palette);
        ok = rank != NULL && palette != NULL &&
             tit_rank_colours(colours.values, colours.uses, colours.count, 8U, f->view->is_swapped, rank);
    }
    for (uint32_t i = 0; ok && i < colours.count; ++i) {
        for (uint32_t c = 0; c < CHANNELS; ++c) {
            const uint32_t from = (f->view->is_swapped && c < 3U) ? 2U - c : c;
            palette[(size_t)c * colours.count + rank[i]] = (int32_t)(colours.values[i] >> (8U * from) & 255U);
        }
    }
    for (uint32_t b = 0; ok && b < f->band_count; ++b) {
        tit_band *band = &f->bands[b];
        for (uint32_t i = 0; i < band->step_ends[band->rows - 1U]; ++i) {
            band->steps[i].colour = rank[band->steps[i].colour];
        }
    }
    tit_drop(rank);
    tit_colours_close(&colours);
    if (!ok) {
        tit_drop(palette);
        return NULL;
    }
    return palette;
}

static bool code_ground(tit_indexed_code *code, folded *f) {
    tit_step_rows *rows = tit_new(f->band_count * sizeof *rows);
    int32_t *palette = NULL;
    uint32_t colours = 0;
    bool ok = rows != NULL;
    if (ok) {
        tit_pool_run(f->pool, f->band_count, read_band, f);
        ok = !atomic_load(&f->failed);
    }
    if (ok) {
        palette = number_colours(f, &colours);
        ok = palette != NULL;
    }
    if (ok && colours <= TIT_MAX_PALETTE) {
        for (uint32_t b = 0; b < f->band_count; ++b) {
            rows[b] = (tit_step_rows){.steps = f->bands[b].steps, .ends = f->bands[b].step_ends};
        }
        const tit_stepped stepped = {
            .frame = {.kind = TIT_FRAME_PICTURE,
                      .width = f->view->width,
                      .height = f->view->height,
                      .group_dim = TIT_STEPS_GROUP,
                      .has_alpha = true},
            .bands = rows,
            .band_rows = BAND_ROWS,
            .palette = palette,
            .colours = colours,
            .channels = CHANNELS,
        };
        ok = tit_code_steps(code, f->pool, &stepped);
    }
    tit_drop(palette);
    tit_drop(rows);
    return ok;
}

bool tit_add_folded(tit_file *file, tit_pool *pool, const tit_view *view, tit_photo_pace pace, bool *fits) {
    folded f = {.view = view, .pool = pool};
    tit_indexed_code ground = {0};
    tit_bits patches = {0};
    bool ok = cut(&f);
    const uint64_t most = (uint64_t)view->width * view->height / PIXELS_OF_A_PATCH;
    *fits = ok && f.strips.count > 0U && f.strips.count <= most && f.strips.items[0].spread > 0U;
    if (ok && *fits) {
        ok = fill_sheet(&f) && code_ground(&ground, &f);
        *fits = ok && ground.fits;
    }
    if (ok && *fits) {
        file->is_wide = file->is_wide || ground.is_wide;
        ok = add_sheet(file, &f, pace) && put_patches(&patches, &f) && tit_add_indexed(file, &ground, &patches);
    }
    for (uint32_t b = 0; f.bands != NULL && b < f.band_count; ++b) {
        tit_free_band(&f.bands[b]);
    }
    tit_drop(f.bands);
    tit_drop(f.maps.like_left);
    tit_drop(f.maps.like_up);
    tit_drop(f.maps.ground);
    tit_drop(f.strips.items);
    tit_drop(f.corners);
    tit_drop(f.pixels);
    return ok;
}
