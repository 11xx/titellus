#include "page.h"

#include <string.h>

#include "deep.h"
#include "folds.h"
#include "memory.h"
#include "strips.h"

static const float clearly_map = 0.5F; /* the cost of a region that is one beyond doubt */

enum {
    FULL_MARKS = 1 << 15, /* on a page that gives all threads something to do */
    MARGIN_SHARE = 32, /* one in so many pixels, at most, that a region may leave out and still fill the page */
};

static void scan_band(void *context, uint32_t worker, uint32_t index) {
    tit_page *p = context;
    (void)worker;
    const tit_band *band = &p->bands[index];
    for (uint32_t y = band->first; y < band->first + band->rows; ++y) {
        uint64_t *like_left = p->maps.like_left + y * p->maps.words;
        const uint64_t *left_above = (y > band->first) ? like_left - p->maps.words : NULL;
        tit_scan_row(&p->view, y, left_above, like_left, p->maps.like_up + y * p->maps.words);
    }
}

static void ground_band(void *context, uint32_t worker, uint32_t index) {
    tit_page *p = context;
    (void)worker;
    const tit_band *band = &p->bands[index];
    uint64_t *scratch = tit_new(tit_ground_scratch(&p->maps, band->rows) * sizeof *scratch);
    if (scratch == NULL) {
        atomic_store(&p->failed, true);
        return;
    }
    tit_find_ground(&p->maps, band->first, band->first + band->rows, scratch);
    tit_drop(scratch);
}

static void read_band(void *context, uint32_t worker, uint32_t index) {
    tit_page *p = context;
    (void)worker;
    if (!tit_read_band(&p->bands[index], &p->view, &p->maps, &p->regions, &p->grid)) {
        atomic_store(&p->failed, true);
    }
}

static bool prepare(tit_page *p, bool may_have_grid) {
    const uint32_t height = p->view.height;
    p->maps = (tit_maps){.words = tit_row_words(p->view.width), .height = height};
    const size_t size = p->maps.words * height * sizeof(uint64_t);
    p->maps.like_left = tit_new(size);
    p->maps.like_up = tit_new(size);
    p->maps.ground = tit_new(size);
    p->band_count = (height + TIT_PAGE_BAND - 1U) / TIT_PAGE_BAND;
    p->bands = tit_new_zeroed(p->band_count, sizeof *p->bands);
    if (p->maps.like_left == NULL || p->maps.like_up == NULL || p->maps.ground == NULL || p->bands == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < p->band_count; ++i) {
        p->bands[i].first = i * TIT_PAGE_BAND;
        p->bands[i].rows = (height - i * TIT_PAGE_BAND < TIT_PAGE_BAND) ? height - i * TIT_PAGE_BAND : TIT_PAGE_BAND;
    }
    tit_pool_run(p->pool, p->band_count, scan_band, p);
    p->is_ruled = tit_is_ruled(&p->maps, p->view.width);
    if (p->is_ruled) {
        memset(p->maps.ground, UINT8_MAX, size);
        return true;
    }
    if (may_have_grid && !tit_find_grid(&p->grid, p->pool, &p->maps, &p->view)) {
        return false;
    }
    tit_pool_run(p->pool, p->band_count, ground_band, p);
    tit_lay_grid(&p->grid, &p->maps);
    const bool ok = !atomic_load(&p->failed) && tit_find_regions(&p->regions, p->pool, &p->maps, p->view.width) &&
                    tit_sort_regions(&p->regions, p->pool, &p->view);
    if (p->regions.count > 0U) {
        tit_pool_widen(p->pool);
    }
    return ok;
}

static void free_bands(tit_page *p) {
    for (uint32_t i = 0; p->bands != NULL && i < p->band_count; ++i) {
        tit_free_band(&p->bands[i]);
        p->bands[i] = (tit_band){.first = p->bands[i].first, .rows = p->bands[i].rows};
    }
}

bool tit_page_is_filled(const tit_page *p) {
    const tit_region *r = p->regions.items;
    const uint64_t area = (uint64_t)p->view.width * p->view.height;
    return p->regions.count == 1U && area - (uint64_t)r->width * r->height <= area / MARGIN_SHARE;
}

/* Of pixels that stand for others. False when memory runs out, and when there are too many for a page. */
static bool name_cells(tit_page *p) {
    bool fits = true;
    if (p->view.deep == NULL || atomic_load(&p->failed)) {
        return true;
    }
    const bool ok = tit_deep_name_cells(p->view.deep, p->pool, p->bands, p->band_count, &fits);
    p->words.is_tangled = ok && !fits;
    return ok && fits;
}

/* Cuts regions into strips. On a page with alpha they stay whole, so that all can tell what is around them. */
static bool fold(tit_page *p) {
    return p->grid.is_taken || p->is_translucent || tit_fold_regions(&p->regions, &p->maps);
}

/* Reads the rows and finds the words in them, once more where drawings turn up, unless one of these is all there is. */
static bool find_words(tit_page *p) {
    tit_regions drawings = {0};
    tit_pool_run(p->pool, p->band_count, read_band, p);
    size_t marks = 0;
    for (uint32_t i = 0; !atomic_load(&p->failed) && i < p->band_count; ++i) {
        marks += tit_band_marks(&p->bands[i], p->bands[i].rows);
    }
    if (marks > FULL_MARKS) {
        tit_pool_widen(p->pool);
    }
    if (!name_cells(p)) {
        return p->words.is_tangled;
    }
    bool ok = !atomic_load(&p->failed) &&
              tit_find_words(&p->words, p->pool, p->bands, p->band_count, &p->view, &p->maps, &drawings);
    if (ok && drawings.count > 0U) {
        for (uint32_t i = 0; ok && i < drawings.count; ++i) {
            ok = tit_add_region(&p->regions, &p->maps, drawings.items[i]);
        }
        tit_free_words(&p->words);
        free_bands(p);
        ok = ok && tit_sort_regions(&p->regions, p->pool, &p->view);
        if (ok && tit_page_is_filled(p)) {
            p->regions.items[0].map_cost = clearly_map; /* what stands on a ground is no photograph */
        }
        ok = ok && fold(p);
        if (ok && !tit_page_is_filled(p)) {
            tit_pool_run(p->pool, p->band_count, read_band, p);
            ok = name_cells(p) && !atomic_load(&p->failed) &&
                 tit_find_words(&p->words, p->pool, p->bands, p->band_count, &p->view, &p->maps, NULL);
        }
    }
    tit_drop(drawings.items);
    return ok;
}

void tit_free_page(tit_page *p) {
    tit_free_words(&p->words);
    free_bands(p);
    tit_drop(p->bands);
    tit_drop(p->maps.like_left);
    tit_drop(p->maps.like_up);
    tit_drop(p->maps.ground);
    tit_drop(p->regions.items);
    p->regions = (tit_regions){0};
    tit_free_grid(&p->grid);
}

/* Finds what is on a page. Where a grid is in the way of a region, all begins anew without it. */
bool tit_read_page(tit_page *p, bool may_have_grid) {
    bool ok = prepare(p, may_have_grid) && fold(p) && (tit_page_is_filled(p) || find_words(p));
    if (ok && tit_grid_is_covered(&p->grid, &p->regions)) {
        tit_free_page(p);
        ok = prepare(p, false) && fold(p) && (tit_page_is_filled(p) || find_words(p));
    }
    return ok && tit_add_strips(&p->grid, &p->words);
}
