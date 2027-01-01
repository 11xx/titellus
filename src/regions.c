#include "regions.h"

#include <float.h>
#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "colours.h"
#include "deep.h"
#include "cells.h"
#include "cpu.h"
#include "logarithm.h"
#include "memory.h"
#include "prices.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    TILE = TIT_REGION_TILE,
    TILE_PIXELS = TILE * TILE,
    TILE_WORD = 64 / TILE, /* tiles that a word of a map covers */
    STRONG_INK = TILE_PIXELS * 3 / 4, /* pixels that are not ground */
    STRONG_NEWS = TILE_PIXELS / 2, /* pixels unlike their left and unlike the one above */
    MIN_TILES = 24, /* in a region, at least; smaller ones may come twice, as letters do */
    MIN_SIDE = 64,
    ROWS_AT_ONCE = 8, /* of tiles */
    SAMPLE_PIXELS = 32768,
    TRIAL_PIXELS = 2048, /* uneven ones, after which a photograph can give itself away */
    PLACE_BITS = 18, /* of a colour in the palette */
    COSTLY = 1000,
    DENSE = 16, /* uneven pixels for each colour, which only drawings and grey pictures have */
    ECHO_WIDTH = 8, /* pixels that have to come again */
    ECHO_SHARE_BITS = 4, /* one in 16 places is looked at */
    ECHO_SLOT_BITS = 14,
    LARGEST_ICON = 1 << 21, /* pixels */
    ECHO_LEAST = 7, /* one in so many places has come before, at least, in what repeats itself */
    MAX_SHIFT = 2 * TILE, /* pixels that a side moves at most */
    SPOT = 64, /* pixels of a row, and rows, that one spot of a quick look stands for */
    NOISY = SPOT / 2, /* pixels in it unlike their left and unlike the one above */
    FAINT = SPOT / 16, /* the same in spots that are all but blank */
    ALMOST_ALL = 16, /* one spot in so many may be even */
};

typedef struct finder {
    tit_maps *maps;
    uint32_t width;
    uint32_t columns;
    uint32_t rows;
    uint8_t *strong;
    uint32_t *stack;
    _Atomic bool failed;
} finder;

/* Adds the bits of each tile of a word to four counters of 16 bits. */
static uint64_t count_tiles(uint64_t v) {
    v -= v >> 1U & UINT64_C(0x5555555555555555);
    v = (v & UINT64_C(0x3333333333333333)) + (v >> 2U & UINT64_C(0x3333333333333333));
    v = (v + (v >> 4U)) & UINT64_C(0x0F0F0F0F0F0F0F0F);
    return (v + (v >> 8U)) & UINT64_C(0x00FF00FF00FF00FF);
}

static void find_strong_tiles(void *context, uint32_t worker, uint32_t index) {
    finder *f = context;
    (void)worker;
    const size_t words = f->maps->words;
    const uint32_t end = ((index + 1U) * ROWS_AT_ONCE < f->rows) ? (index + 1U) * ROWS_AT_ONCE : f->rows;
    uint64_t *ink = tit_new(2U * words * sizeof *ink);
    if (ink == NULL) {
        atomic_store(&f->failed, true);
        return;
    }
    uint64_t *news = ink + words;
    for (uint32_t row = index * ROWS_AT_ONCE; row < end; ++row) {
        memset(ink, 0, 2U * words * sizeof *ink);
        for (size_t y = (size_t)row * TILE; y < ((size_t)row + 1U) * TILE; ++y) {
            const uint64_t *ground = f->maps->ground + y * words;
            const uint64_t *left = f->maps->like_left + y * words;
            const uint64_t *up = f->maps->like_up + y * words;
            for (size_t i = 0; i < words; ++i) {
                ink[i] += count_tiles(~ground[i]);
                news[i] += count_tiles(~(ground[i] | left[i] | up[i]));
            }
        }
        for (uint32_t x = 0; x < f->columns; ++x) {
            const uint32_t shift = x % TILE_WORD * 16U;
            f->strong[(size_t)row * f->columns + x] = (ink[x / TILE_WORD] >> shift & 0xFFFFU) >= STRONG_INK &&
                                                      (news[x / TILE_WORD] >> shift & 0xFFFFU) >= STRONG_NEWS;
        }
    }
    tit_drop(ink);
}

/* The pixels of a stretch of a row that are not ground. */
static uint32_t ink_in_row(const finder *f, uint32_t y, uint32_t x, uint32_t width) {
    const uint64_t *ground = f->maps->ground + y * f->maps->words;
    uint32_t count = 0;
    while (width > 0U) {
        const uint32_t bit = x % 64U;
        const uint32_t part = (64U - bit < width) ? 64U - bit : width;
        const uint64_t mask = (part == 64U) ? UINT64_MAX : ((UINT64_C(1) << part) - 1U) << bit;
        count += (uint32_t)__builtin_popcountll(~ground[x / 64U] & mask);
        x += part;
        width -= part;
    }
    return count;
}

static uint32_t ink_in_column(const finder *f, uint32_t x, uint32_t y, uint32_t height) {
    const uint64_t *word = f->maps->ground + y * f->maps->words + x / 64U;
    uint32_t count = 0;
    for (uint32_t i = 0; i < height; ++i) {
        count += (uint32_t)(~word[i * f->maps->words] >> (x % 64U) & 1U);
    }
    return count;
}

/* The ink in the outermost line of a box on one side: its top, bottom, left or right. */
static bool is_inked(const finder *f, const tit_region *r, uint32_t side) {
    if (side < 2U) {
        return ink_in_row(f, (side == 0U) ? r->y : r->y + r->height - 1U, r->x, r->width) * 2U >= r->width;
    }
    return ink_in_column(f, (side == 2U) ? r->x : r->x + r->width - 1U, r->y, r->height) * 2U >= r->height;
}

/* Makes a box larger or smaller by one line on one side; false when it cannot be. */
static bool move_side(const finder *f, tit_region *r, uint32_t side, bool out) {
    uint32_t *start = (side < 2U) ? &r->y : &r->x;
    uint32_t *size = (side < 2U) ? &r->height : &r->width;
    const uint32_t limit = (side < 2U) ? f->maps->height : f->width;
    const bool at_start = side % 2U == 0U;
    if (out ? (at_start ? *start == 0U : *start + *size == limit) : *size == 1U) {
        return false;
    }
    if (at_start) {
        *start = out ? *start - 1U : *start + 1U;
    }
    *size = out ? *size + 1U : *size - 1U;
    return true;
}

/* Moves the sides of a box to where the ground begins: its outer lines are mostly ink and those beyond are not. */
static void fit(const finder *f, tit_region *r) {
    for (uint32_t side = 0; side < 4U; ++side) {
        uint32_t shift = 0;
        while (shift < MAX_SHIFT && !is_inked(f, r, side) && move_side(f, r, side, false)) {
            shift += 1U;
        }
        while (shift < MAX_SHIFT && move_side(f, r, side, true)) {
            shift += 1U;
            if (!is_inked(f, r, side)) {
                (void)move_side(f, r, side, false);
                break;
            }
        }
    }
}

static bool overlaps(const tit_region *a, const tit_region *b) {
    return a->x < b->x + b->width && b->x < a->x + a->width && a->y < b->y + b->height && b->y < a->y + a->height;
}

/* Grows a region over what it overlaps, until it stands alone. */
static void merge(tit_regions *found, tit_region *r) {
    for (uint32_t i = 0; i < found->count;) {
        const tit_region other = found->items[i];
        if (!overlaps(r, &other)) {
            i += 1U;
            continue;
        }
        const uint32_t right = (r->x + r->width > other.x + other.width) ? r->x + r->width : other.x + other.width;
        const uint32_t bottom = (r->y + r->height > other.y + other.height) ? r->y + r->height : other.y + other.height;
        r->x = (r->x < other.x) ? r->x : other.x;
        r->y = (r->y < other.y) ? r->y : other.y;
        r->width = right - r->x;
        r->height = bottom - r->y;
        found->items[i] = found->items[--found->count];
        i = 0;
    }
}

/* Follows the strong tiles that hang together with one, and returns how many there are and their box. */
static uint32_t follow(finder *f, uint32_t first, tit_region *box) {
    uint32_t depth = 0;
    uint32_t tiles = 0;
    uint32_t left = UINT32_MAX;
    uint32_t top = UINT32_MAX;
    uint32_t right = 0;
    uint32_t bottom = 0;
    f->stack[depth++] = first;
    f->strong[first] = 0;
    while (depth > 0U) {
        const uint32_t at = f->stack[--depth];
        const uint32_t x = at % f->columns;
        const uint32_t y = at / f->columns;
        tiles += 1U;
        left = (x < left) ? x : left;
        right = (x > right) ? x : right;
        top = (y < top) ? y : top;
        bottom = (y > bottom) ? y : bottom;
        const uint32_t near[4] = {at - 1U, at + 1U, at - f->columns, at + f->columns};
        const bool inside[4] = {x > 0U, x + 1U < f->columns, y > 0U, y + 1U < f->rows};
        for (uint32_t i = 0; i < 4U; ++i) {
            if (inside[i] && f->strong[near[i]] != 0U) {
                f->strong[near[i]] = 0;
                f->stack[depth++] = near[i];
            }
        }
    }
    *box = (tit_region){
        .x = left * TILE,
        .y = top * TILE,
        .width = (right + 1U - left) * TILE,
        .height = (bottom + 1U - top) * TILE,
    };
    return tiles;
}

static void clear_ground(tit_maps *maps, const tit_region *r) {
    for (uint32_t y = r->y; y < r->y + r->height; ++y) {
        uint64_t *ground = maps->ground + y * maps->words;
        for (uint32_t x = r->x; x < r->x + r->width;) {
            const uint32_t bit = x % 64U;
            const uint32_t left = r->x + r->width - x;
            const uint32_t part = (64U - bit < left) ? 64U - bit : left;
            ground[x / 64U] &= ~((part == 64U) ? UINT64_MAX : ((UINT64_C(1) << part) - 1U) << bit);
            x += part;
        }
    }
}

bool tit_add_region(tit_regions *found, tit_maps *maps, tit_region box) {
    const tit_region own = box;
    merge(found, &box);
    if (box.x != own.x || box.y != own.y || box.width != own.width || box.height != own.height) {
        box.map_cost = 0.0F;
    }
    tit_region *grown = tit_grow(found->items, &found->capacity, found->count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    found->items = grown;
    found->items[found->count++] = box;
    clear_ground(maps, &box);
    return true;
}

bool tit_find_regions(tit_regions *found, tit_pool *pool, tit_maps *maps, uint32_t width) {
    finder f = {.maps = maps, .width = width, .columns = width / TILE, .rows = maps->height / TILE};
    const size_t tiles = (size_t)f.columns * f.rows;
    if (tiles == 0U) {
        return true;
    }
    f.strong = tit_new(tiles);
    f.stack = tit_new(tiles * sizeof *f.stack);
    bool ok = f.strong != NULL && f.stack != NULL;
    if (ok) {
        tit_pool_run(pool, (f.rows + ROWS_AT_ONCE - 1U) / ROWS_AT_ONCE, find_strong_tiles, &f);
        ok = !atomic_load(&f.failed);
    }
    for (uint32_t i = 0; ok && i < tiles; ++i) {
        tit_region box;
        if (f.strong[i] == 0U) {
            continue;
        }
        const uint32_t count = follow(&f, i, &box);
        if (count < MIN_TILES || (uint64_t)count * TILE_PIXELS * 2U < (uint64_t)box.width * box.height) {
            continue;
        }
        fit(&f, &box);
        if (box.width >= MIN_SIDE && box.height >= MIN_SIDE) {
            ok = tit_add_region(found, maps, box);
        }
    }
    tit_drop(f.strong);
    tit_drop(f.stack);
    return ok;
}

/* What some rows of a region say about its uneven pixels, those unlike the one to the left or the one above. */
typedef struct sample {
    tit_colours colours;
    uint32_t pixels;
    uint32_t uneven;
    uint64_t changes; /* what they take as changes, in sixteenths of a bit */
    bool has_hue; /* not all are grey */
} sample;

/* Two rows of a region, one above the other, as pixels and as cells. */
typedef struct sampled_rows {
    uint32_t *pixels[2];
    uint32_t *cells[2];
} sampled_rows;

static bool sample_row(sample *s, const tit_view *view, const tit_region *r, uint32_t y, const sampled_rows *rows) {
    for (uint32_t i = 0; i < 2U; ++i) {
        uint32_t *restrict pixels = rows->pixels[i];
        uint32_t *restrict cells = rows->cells[i];
        tit_load_pixels(view, r->x, y - 1U + i, r->width, pixels);
        for (uint32_t x = 0; x < r->width; ++x) {
            cells[x] = tit_spread_pixel(pixels[x]);
        }
    }
    const uint32_t *row = rows->pixels[1];
    uint32_t left = row[0];
    uint32_t uneven = 0;
    for (uint32_t x = 0; x < r->width; ++x) {
        const uint32_t pixel = row[x];
        if (pixel != left || pixel != rows->pixels[0][x]) {
            const int32_t alpha = (int32_t)(pixel >> 24U) - (int32_t)(left >> 24U); /* 0 where it is ignored */
            s->changes += (alpha != 0) ? tit_price_size(alpha) : 0U;
            s->has_hue = s->has_hue || ((pixel ^ pixel >> 8U) & 0xFFFFU) != 0U;
            uneven += 1U;
            if (tit_colours_add(&s->colours, pixel, 1U) == UINT32_MAX) {
                return false;
            }
        }
        left = pixel;
    }
    /* The others are priced as well, each as three channels that do not change. */
    const uint32_t others = (r->width - uneven) * 3U * (uint32_t)TIT_PRICE_LEAST;
    s->changes += tit_price_row(rows->cells[1], rows->cells[0], r->width, rows->cells[1][0], rows->cells[0][0]).sum;
    s->changes -= others;
    s->uneven += uneven;
    s->pixels += r->width;
    return true;
}

/* How many pixels of the region there are for each one of the sample. */
static float share_of(const sample *s, const tit_region *r) {
    return (float)r->width * (float)r->height / (float)s->pixels;
}

/*
 * The bits that the uneven pixels of a sample take as places in a palette. All of the region has more colours than the
 * sample, but far fewer than their share.
 */
static float price_places(const sample *s, const tit_region *r) {
    const float larger = share_of(s, r);
    const float growth = exp2f(0.4F * tit_log2((uint32_t)larger + 1U));
    const float colours = (float)s->colours.count * growth;
    float places = (float)PLACE_BITS * colours / larger;
    const float log_total = tit_log2(s->uneven + 1U);
    for (uint32_t i = 0; i < s->colours.count; ++i) {
        const uint32_t uses = s->colours.uses[i];
        places += (float)uses * (1.5F + 0.5F * (log_total - tit_log2(uses)));
    }
    return places;
}

/* What they take as places, as a share of what they take as changes. */
static float map_cost(const sample *s, float places) {
    /* Both are taken from single pixels, while drawings repeat themselves and the grey of a photograph is smooth. */
    const float margin = s->has_hue ? ((s->uneven > DENSE * s->colours.count) ? 1.45F : 1.05F) : 0.85F;
    return places * 16.0F / ((float)(s->changes + 1U) * margin);
}

/* Looks at some rows of a region. is_photo becomes true where it may and the first of them have too many colours. */
static bool sample_region(sample *s, const tit_region *r, const tit_view *view, bool *is_photo) {
    const size_t room = (size_t)r->width + TIT_CELLS_LOADED;
    uint32_t *memory = tit_new(4U * room * sizeof *memory);
    bool ok = tit_colours_open(&s->colours) && memory != NULL;
    sampled_rows rows = {.pixels = {NULL}, .cells = {NULL}};
    for (uint32_t i = 0; ok && i < 2U; ++i) {
        rows.pixels[i] = memory + i * room;
        rows.cells[i] = memory + (i + 2U) * room;
    }
    const uint32_t count = SAMPLE_PIXELS / r->width + 1U;
    const uint32_t step = r->height / count + 1U;
    for (uint32_t y = step / 2U + 1U; ok && y < r->height; y += step) {
        ok = sample_row(s, view, r, r->y + y, &rows);
        if (is_photo != NULL && s->uneven > TRIAL_PIXELS && s->colours.count * 2U > s->uneven) {
            *is_photo = true;
            break;
        }
    }
    tit_drop(memory);
    return ok;
}

static void set_cost(tit_region *r, float cost) {
    r->map_cost = cost;
    r->is_map = cost < 1.0F;
}

bool tit_sort_region(tit_region *r, const tit_view *view) {
    sample s = {0};
    bool is_photo = false;
    const bool ok = sample_region(&s, r, view, &is_photo);
    set_cost(r, (ok && !is_photo && s.pixels > 0U) ? map_cost(&s, price_places(&s, r)) : (float)COSTLY);
    tit_colours_close(&s.colours);
    return ok;
}

bool tit_estimate_region(tit_region *r, const tit_view *view, tit_estimate *e) {
    sample s = {0};
    *e = (tit_estimate){.bytes = FLT_MAX};
    const bool ok = sample_region(&s, r, view, NULL);
    set_cost(r, (float)COSTLY);
    if (ok && s.pixels > 0U) {
        const float places = price_places(&s, r);
        const float changes = (float)s.changes / 16.0F;
        set_cost(r, map_cost(&s, places));
        e->bytes = ((places < changes) ? places : changes) * share_of(&s, r) / 8.0F;
        e->uneven = (float)s.uneven / (float)s.pixels;
        e->repeats = s.has_hue ? (float)s.uneven / (float)(s.colours.count + 1U) : 0.0F;
    }
    tit_colours_close(&s.colours);
    return ok;
}

typedef struct sorter {
    tit_regions *regions;
    const tit_view *view;
    _Atomic bool failed;
} sorter;

static void sort_one(void *context, uint32_t worker, uint32_t index) {
    sorter *s = context;
    (void)worker;
    tit_region *r = &s->regions->items[index];
    if (r->map_cost == 0.0F && !tit_sort_region(r, s->view)) {
        atomic_store(&s->failed, true);
    }
}

bool tit_sort_regions(tit_regions *regions, tit_pool *pool, const tit_view *view) {
    sorter s = {.regions = regions, .view = view};
    tit_pool_run(pool, regions->count, sort_one, &s);
    return !atomic_load(&s.failed);
}

enum {
    LOOK_AT_ONCE = 64, /* pixels */
    LOOK_ROWS = 64, /* that a thread takes at a time */
    LEFT_MIX = INT32_C(-0x7A143589), /* odd factors that spread what is multiplied */
    PAIR_MIX = INT32_C(-0x61C8864F),
};

static inline uint32_t mix_pair(uint32_t here, uint32_t left) {
    return (here ^ left * (uint32_t)LEFT_MIX) * (uint32_t)PAIR_MIX;
}

/*
 * A bit for each of up to 64 pixels where a row changes, and which is looked at. The pixels themselves say which are,
 * so that all that are alike are.
 */
static uint64_t find_changes_plain(const uint32_t *row, const uint32_t *above, uint32_t count) {
    uint64_t found = 0;
    for (uint32_t x = 0; x < count; ++x) {
        const uint32_t left = *(row + x - 1);
        const bool is_even = row[x] == left || (row[x] == above[x] && left == *(above + x - 1));
        found |= (uint64_t)(!is_even && mix_pair(row[x], left) >> (32U - ECHO_SHARE_BITS) == 0U) << x;
    }
    return found;
}

#if TIT_VECTORS
TIT_AVX2 static uint64_t find_changes_avx2(const uint32_t *row, const uint32_t *above) {
    enum { LANES = 8 };
    uint64_t found = 0;
    for (uint32_t x = 0; x < LOOK_AT_ONCE; x += LANES) {
        const __m256i here = _mm256_loadu_si256((const __m256i *)(const void *)(row + x));
        const __m256i left = _mm256_loadu_si256((const __m256i *)(const void *)(row + x - 1));
        const __m256i is_up = _mm256_cmpeq_epi32(here, _mm256_loadu_si256((const __m256i *)(const void *)(above + x)));
        const __m256i is_up_left =
            _mm256_cmpeq_epi32(left, _mm256_loadu_si256((const __m256i *)(const void *)(above + x - 1)));
        const __m256i is_even = _mm256_or_si256(_mm256_cmpeq_epi32(here, left), _mm256_and_si256(is_up, is_up_left));
        if (_mm256_movemask_epi8(is_even) == -1) {
            continue;
        }
        const __m256i mixed = _mm256_xor_si256(here, _mm256_mullo_epi32(left, _mm256_set1_epi32(LEFT_MIX)));
        const __m256i pair = _mm256_mullo_epi32(mixed, _mm256_set1_epi32(PAIR_MIX));
        const __m256i is_chosen =
            _mm256_cmpeq_epi32(_mm256_srli_epi32(pair, 32 - ECHO_SHARE_BITS), _mm256_setzero_si256());
        const __m256i both = _mm256_andnot_si256(is_even, is_chosen);
        found |= (uint64_t)(uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(both)) << x;
    }
    return found;
}
#endif

static uint64_t find_changes(const uint32_t *row, const uint32_t *above, uint32_t count) {
#if TIT_VECTORS
    if (count >= LOOK_AT_ONCE && tit_cpu_has_vectors()) {
        return find_changes_avx2(row, above);
    }
#endif
    return find_changes_plain(row, above, (count < LOOK_AT_ONCE) ? count : LOOK_AT_ONCE);
}

/* The places where pixels change that are looked at, in some rows: a hash of the pixels that begin at each. */
typedef struct look_band {
    uint64_t *hashes;
    size_t capacity;
    size_t count;
} look_band;

typedef struct looker {
    const tit_view *view;
    look_band *bands;
    _Atomic bool failed;
} looker;

static bool look_at_row(look_band *b, const uint32_t *row, const uint32_t *above, uint32_t width) {
    const uint32_t end = (width >= ECHO_WIDTH) ? width - ECHO_WIDTH + 1U : 0U;
    for (uint32_t from = 1; from < end; from += LOOK_AT_ONCE) {
        uint64_t left = find_changes(row + from, above + from, end - from);
        if (left == 0U) {
            continue;
        }
        uint64_t *grown = tit_grow(b->hashes, &b->capacity, b->count + LOOK_AT_ONCE, sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        b->hashes = grown;
        for (; left != 0U; left &= left - 1U) {
            const uint32_t *at = row + from + (uint32_t)__builtin_ctzll(left);
            uint64_t hash = mix_pair(*at, *(at - 1));
            for (uint32_t i = 1; i < ECHO_WIDTH; ++i) {
                hash = (hash ^ at[i]) * UINT64_C(0x9E3779B97F4A7C15);
                hash ^= hash >> 32U;
            }
            b->hashes[b->count++] = hash;
        }
    }
    return true;
}

static void look_at_band(void *context, uint32_t worker, uint32_t index) {
    looker *l = context;
    const tit_view *v = l->view;
    const uint32_t first = index * LOOK_ROWS;
    const uint32_t end = (v->height - first < LOOK_ROWS) ? v->height : first + LOOK_ROWS;
    (void)worker;
    uint32_t *rows = tit_new(2U * (size_t)v->width * sizeof *rows);
    bool ok = rows != NULL;
    for (uint32_t y = (first > 0U) ? first - 1U : 0U; ok && y < end; ++y) {
        uint32_t *row = rows + (size_t)(y % 2U) * v->width;
        tit_load_pixels(v, 0U, y, v->width, row);
        ok = y < first || y == 0U ||
             look_at_row(&l->bands[index], row, rows + (size_t)(1U - y % 2U) * v->width, v->width);
    }
    if (!ok) {
        atomic_store(&l->failed, true);
    }
    tit_drop(rows);
}

/* The places of a picture that were looked at, and those of them that have come before. */
typedef struct echo_count {
    uint32_t looks;
    uint32_t echoes;
} echo_count;

static echo_count add_echoes(const look_band *bands, uint32_t count, uint32_t *seen) {
    echo_count c = {0};
    for (uint32_t i = 0; i < count; ++i) {
        for (size_t k = 0; k < bands[i].count; ++k) {
            const uint64_t hash = bands[i].hashes[k];
            uint32_t *slot = &seen[hash >> (64U - ECHO_SLOT_BITS)];
            const uint32_t mark = (uint32_t)hash | 1U;
            c.echoes += (*slot == mark) ? 1U : 0U;
            c.looks += 1U;
            *slot = mark;
        }
    }
    return c;
}

/* False when memory runs out. */
static bool count_echoes(tit_pool *pool, const tit_view *view, echo_count *found) {
    const uint32_t count = (view->height + LOOK_ROWS - 1U) / LOOK_ROWS;
    looker l = {.view = view, .bands = tit_new_zeroed(count, sizeof *l.bands)};
    uint32_t *seen = tit_new_zeroed((size_t)1U << ECHO_SLOT_BITS, sizeof *seen);
    bool ok = seen != NULL && l.bands != NULL;
    if (ok) {
        tit_pool_run(pool, count, look_at_band, &l);
        ok = !atomic_load(&l.failed);
    }
    *found = ok ? add_echoes(l.bands, count, seen) : (echo_count){0};
    for (uint32_t i = 0; l.bands != NULL && i < count; ++i) {
        tit_drop(l.bands[i].hashes);
    }
    tit_drop(l.bands);
    tit_drop(seen);
    return ok;
}

/* Whether so much of a picture is clear as it is around an icon, but not around a window and its shadow. */
static bool is_mostly_around(const tit_view *view) {
    enum { STEP = 8, SHARE = 4 };
    uint32_t clear = 0;
    uint32_t pixels = 0;
    for (uint32_t y = STEP / 2U; y < view->height; y += STEP) {
        const uint8_t *alpha = view->pixels + y * view->stride + 3U;
        for (uint32_t x = 0; x < view->width; ++x) {
            clear += (alpha[(size_t)x * view->bytes] == 0U) ? 1U : 0U;
        }
        pixels += view->width;
    }
    return clear > pixels / SHARE;
}

bool tit_is_icon(tit_pool *pool, const tit_view *view, bool *is_icon) {
    *is_icon = (uint64_t)view->width * view->height <= LARGEST_ICON && is_mostly_around(view);
    if (!*is_icon) {
        return true;
    }
    echo_count c;
    const bool ok = count_echoes(pool, view, &c);
    *is_icon = ok && c.echoes * ECHO_LEAST < c.looks;
    return ok;
}

bool tit_repeats_itself(tit_pool *pool, const tit_view *view, bool *repeats) {
    enum {
        NARROW = 32,
        MOST = 3 /* two in so many places */,
        FEW = 1024 /* pixels for each place that is looked at */
    };
    *repeats = view->width < NARROW || view->height < NARROW;
    if (*repeats) {
        return true;
    }
    echo_count c;
    const bool ok = count_echoes(pool, view, &c);
    /* Two or three colours may have no pair of neighbours that is looked at, and patterns have few colours. */
    const bool is_unknown = c.looks < (uint64_t)view->width * view->height / FEW;
    *repeats = is_unknown || c.echoes * MOST > c.looks * 2U;
    return ok;
}

/* How many pixels of a spot are new: unlike the one to their left and the one above. */
static uint32_t count_news(const tit_view *view, uint32_t first, uint32_t y) {
    uint32_t news = 0;
    uint32_t left = tit_view_pixel(view, first, y);
    for (uint32_t x = first + 1U; x < first + SPOT; ++x) {
        const uint32_t pixel = tit_view_pixel(view, x, y);
        news += (pixel != left && pixel != tit_view_pixel(view, x, y - 1U)) ? 1U : 0U;
        left = pixel;
    }
    return news;
}

/*
 * The map cost from which a picture is a photograph. Names for what deep samples stand for take longer than all else,
 * so with these it is enough that no map would be tried. Smooth ones have to be clearer in grey, as drawings of maps
 * have few greys too.
 */
static float least_photo_cost(const tit_view *view, bool is_smooth) {
    static const float untried = 1.2F;
    static const float clear = 1.6F;
    return (view->deep == NULL) ? (float)COSTLY : (is_smooth && view->deep->is_grey) ? clear : untried;
}

/* Smooth photographs have neighbours that are often alike, but nowhere all of them as on a page. */
bool tit_is_all_photo(const tit_view *view, bool *is_photo) {
    const uint32_t columns = view->width / SPOT;
    const uint32_t rows = view->height / SPOT;
    uint32_t even = 0;
    uint32_t blank = 0;
    *is_photo = false;
    for (uint32_t row = 0; row < rows; ++row) {
        const uint32_t y = row * SPOT + SPOT / 2U;
        for (uint32_t column = 0; column < columns; ++column) {
            const uint32_t news = count_news(view, column * SPOT, y);
            even += (news < NOISY) ? 1U : 0U;
            blank += (news < FAINT) ? 1U : 0U;
        }
        if (((view->deep != NULL) ? blank : even) * ALMOST_ALL > columns * rows) {
            return true;
        }
    }
    if (columns * rows < MIN_TILES) {
        return true;
    }
    tit_region all = {.width = view->width, .height = view->height};
    const bool ok = tit_sort_region(&all, view);
    *is_photo = all.map_cost >= least_photo_cost(view, even * ALMOST_ALL > columns * rows);
    return ok;
}
