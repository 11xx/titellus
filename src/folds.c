#include "folds.h"

#include <string.h>

#include "memory.h"

enum {
    STRIP_ROWS = 32,
    BLOCK = 4, /* columns that are even together or not */
    GAP = 8, /* columns of even ones that a strip goes over, as each strip takes some bytes too */
    BUSY_TENTHS = 8, /* the largest part of a region that strips may cover */
    MOST_STRIPS = 8192, /* of all regions, since each is compared with the rows of the picture */
    SPREAD_ONE = 16,
};

/* Up to 32 bits of a row of a map. */
static uint32_t bits_at(const uint64_t *row, size_t words, uint32_t x, uint32_t count) {
    const uint32_t bit = x % 64U;
    const size_t word = x / 64U;
    uint64_t bits = row[word] >> bit;
    if (bit + count > 64U && word + 1U < words) {
        bits |= row[word + 1U] << (64U - bit);
    }
    return (uint32_t)(bits & ((UINT64_C(1) << count) - 1U));
}

typedef struct folder {
    const tit_maps *maps;
    tit_regions strips;
    uint64_t *left; /* a bit for each column: some pixel of the band is unlike its left */
    uint64_t *up; /* or unlike the one above it in the band */
    uint32_t shelf; /* pixels that strips cover on the last one */
    uint64_t busy; /* pixels in the strips of a region */
} folder;

static bool add(folder *f, const tit_region *r) {
    tit_region *grown = tit_grow(f->strips.items, &f->strips.capacity, f->strips.count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    f->strips.items = grown;
    grown[f->strips.count++] = *r;
    return true;
}

/* Adds a strip in parts that fill the shelves of a sheet to their ends. */
static bool add_strip(folder *f, const tit_region *r, uint32_t x, uint32_t end, uint32_t y, uint32_t rows) {
    while (x < end) {
        const uint32_t room = TIT_FOLD_WIDTH - f->shelf;
        const uint32_t width = (end - x < room) ? end - x : room;
        tit_region strip = *r;
        strip.x = x;
        strip.y = y;
        strip.width = width;
        strip.height = rows;
        if (!add(f, &strip)) {
            return false;
        }
        f->shelf = (f->shelf + width) % TIT_FOLD_WIDTH;
        f->busy += (uint64_t)width * rows;
        x += width;
    }
    return true;
}

static bool fold_band(folder *f, const tit_region *r, uint32_t y, uint32_t rows) {
    const size_t words = f->maps->words;
    const size_t first = r->x / 64U;
    const size_t last = (r->x + r->width - 1U) / 64U;
    memset(f->left + first, 0, (last - first + 1U) * sizeof *f->left);
    memset(f->up + first, 0, (last - first + 1U) * sizeof *f->up);
    for (uint32_t i = 0; i < rows; ++i) {
        const uint64_t *left = f->maps->like_left + (size_t)(y + i) * words;
        const uint64_t *up = f->maps->like_up + (size_t)(y + i) * words;
        for (size_t w = first; w <= last; ++w) {
            f->left[w] |= ~left[w];
            f->up[w] |= (i > 0U) ? ~up[w] : 0U;
        }
    }
    uint32_t start = 0;
    uint32_t end = 0;
    for (uint32_t x = r->x; x < r->x + r->width; x += BLOCK) {
        const uint32_t left = r->x + r->width - x;
        const uint32_t width = (left < BLOCK) ? left : BLOCK;
        const bool is_even = (bits_at(f->left, words, x, width) >> 1U | bits_at(f->up, words, x, width)) == 0U;
        if (is_even) {
            continue;
        }
        if (end > start && x - end > GAP) {
            if (!add_strip(f, r, start, end, y, rows)) {
                return false;
            }
            start = x;
        }
        start = (end > start) ? start : x;
        end = x + width;
    }
    return end == start || add_strip(f, r, start, end, y, rows);
}

static void set_bits(uint64_t *row, uint32_t x, uint32_t end, bool value) {
    while (x < end) {
        const uint32_t bit = x % 64U;
        const uint32_t count = (64U - bit < end - x) ? 64U - bit : end - x;
        const uint64_t mask = ((count == 64U) ? UINT64_MAX : (UINT64_C(1) << count) - 1U) << bit;
        row[x / 64U] = value ? row[x / 64U] | mask : row[x / 64U] & ~mask;
        x += count;
    }
}

static void set_ground(const tit_maps *maps, const tit_region *r, bool value) {
    for (uint32_t y = r->y; y < r->y + r->height; ++y) {
        set_bits(maps->ground + (size_t)y * maps->words, r->x, r->x + r->width, value);
    }
}

bool tit_fold_regions(tit_regions *regions, const tit_maps *maps) {
    folder f = {.maps = maps, .left = tit_new(2U * maps->words * sizeof *f.left)};
    if (f.left == NULL) {
        return false;
    }
    f.up = f.left + maps->words;
    bool ok = true;
    const uint32_t count = regions->count;
    for (uint32_t i = 0; ok && i < count; ++i) {
        const tit_region r = regions->items[i];
        const uint32_t before = f.strips.count;
        const uint32_t shelf = f.shelf;
        f.busy = 0;
        for (uint32_t y = 0; ok && y < r.height && f.strips.count <= MOST_STRIPS; y += STRIP_ROWS) {
            ok = fold_band(&f, &r, r.y + y, (r.height - y < STRIP_ROWS) ? r.height - y : STRIP_ROWS);
        }
        const uint64_t area = (uint64_t)r.width * r.height;
        if (ok && f.strips.count <= MOST_STRIPS && f.busy * 10U <= area * BUSY_TENTHS) {
            set_ground(maps, &r, true);
            for (uint32_t k = before; k < f.strips.count; ++k) {
                f.strips.items[k].spread = (uint32_t)(area * SPREAD_ONE / (f.busy + 1U));
                set_ground(maps, &f.strips.items[k], false);
            }
        } else if (ok) {
            f.strips.count = before;
            f.shelf = shelf;
            ok = add(&f, &r);
        }
    }
    if (ok) {
        tit_drop(regions->items);
        *regions = f.strips;
    } else {
        tit_drop(f.strips.items);
    }
    tit_drop(f.left);
    return ok;
}
