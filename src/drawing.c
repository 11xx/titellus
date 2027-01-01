#include "drawing.h"

#include <stdatomic.h>
#include <string.h>

#include "cells.h"
#include "colours.h"
#include "copies.h"
#include "cpu.h"
#include "deep.h"
#include "drawing_tree.h"
#include "memory.h"
#include "neighbours.h"
#include "numbers.h"
#include "palette.h"
#include "shared_palette.h"
#include "sort.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    MAX_COLOURS = 32000, /* in a group; with more, places in a palette take more than changes between neighbours */
    DENSE_BITS = 3, /* a pixel, above which hardly any copies pay */
    OTHER_LEAVES = TIT_PLACE_CONTEXTS + 9, /* at most, for the rows of the palettes */
    FIRST_LEAF = TIT_PALETTE_CONTEXTS + TIT_PLACE_CONTEXTS, /* the context of the first of the pixels' leaves */
    COLOUR_BITS = 20, /* that a colour takes in a shared palette, with some for the work, */
    SAVED_BITS = 10, /* and that each group saves on a colour from there, about */
    WIDE_COLOURS = 1 << 16,
    COUNTED = 1 << 18, /* pixels that are enough to grow the tree from, about */
    SMALL_GROUP = 128,
    SMALL_GROUPS_FROM = 1 << 17, /* pixels of a drawing: with fewer, the palettes of more groups cost too much */
    SMALL_GROUPS_TO = 1 << 21,
};

typedef struct group {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint16_t *places;
    uint64_t alike[TIT_DRAWING_GROUP / 64]; /* a bit for each row that is surely like the one above */
    uint64_t *keys; /* of its colours, in the order of its palette */
    uint32_t colours;
    tit_symbols symbols; /* the palette's numbers and then the pixels' */
    tit_bits out;
} group;

typedef struct coder {
    const tit_drawing *drawing;
    tit_pool *pool;
    uint32_t channels;
    uint32_t step; /* one in this many rows is counted */
    uint32_t count;
    uint32_t columns;
    group *groups;
    uint32_t sums; /* so many of all that is counted, which end up in the first */
    tit_box_sums *counts;
    tit_shared_palette shared; /* of all groups too, or empty */
    tit_tree tree;
    tit_drawing_leaves leaves;
    tit_counts *symbol_counts;
    uint32_t symbol_sums; /* how many of them */
    tit_codes codes;
    tit_symbols palette; /* of the first stream, which are the numbers of the shared palette */
    tit_bits front; /* all in front of the groups */
    _Atomic bool failed;
    _Atomic bool fits;
} coder;

static int32_t channel_of(const tit_drawing *d, uint32_t pixel, uint32_t channel) {
    if (d->cells != NULL) {
        return (channel < 3U) ? tit_cell_channel(pixel, channel) : 0;
    }
    return (int32_t)(pixel >> (8U * channel) & 0xFFU);
}

/* The channel that stands for one in a key. Keys sort by green first, but red first makes smaller drawings. */
static uint32_t key_place(uint32_t channel) {
    return (channel < 2U) ? 1U - channel : channel;
}

static uint64_t key_of(const tit_drawing *d, uint32_t pixel) {
    return tit_colour_key(channel_of(d, pixel, key_place(0U)), channel_of(d, pixel, key_place(1U)),
                          channel_of(d, pixel, 2U), channel_of(d, pixel, 3U));
}

/*
 * Puts the most used colours first. Behind them come classes, each seven times as large as all before it, that are
 * sorted by colour: this makes the palette small and hardly costs the pixels anything.
 */
static bool make_palette(const coder *c, group *g, const tit_colours *colours, uint16_t *place_of) {
    enum {
        FIRST = 2,
        GROWTH = 8, /* from the end of one class to that of the next */
        LOW_BITS = 16, /* of a key, for the number of a colour */
    };
    const uint32_t count = colours->count;
    uint64_t *keys = tit_new(2U * (size_t)count * sizeof *keys);
    g->keys = tit_new((size_t)count * sizeof *g->keys);
    if (keys == NULL || g->keys == NULL) {
        tit_drop(keys);
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        keys[i] = (uint64_t)~colours->uses[i] << 32U | i;
    }
    tit_sort_keys(keys, keys + count, count, 32U, 32U + 17U);
    for (uint32_t first = FIRST; first < count; first *= GROWTH) {
        const uint32_t end = (count / GROWTH < first) ? count : first * GROWTH;
        for (uint32_t k = first; k < end; ++k) {
            const uint32_t i = (uint32_t)keys[k];
            keys[k] = key_of(c->drawing, colours->values[i]) << LOW_BITS | i;
        }
        tit_sort_keys(keys + first, keys + count, end - first, LOW_BITS, LOW_BITS + TIT_KEY_BITS);
        for (uint32_t k = first; k < end; ++k) {
            keys[k] &= (1U << LOW_BITS) - 1U;
        }
        if (end == count) {
            break;
        }
    }
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = (uint32_t)keys[k];
        place_of[i] = (uint16_t)k;
        g->keys[k] = key_of(c->drawing, colours->values[i]);
    }
    g->colours = count;
    tit_drop(keys);
    return true;
}

/* A bit for each pixel of a row of a group. */
typedef struct row_bits {
    uint64_t starts[TIT_DRAWING_GROUP / 64]; /* those unlike the one to the left, and the first */
    uint64_t known[TIT_DRAWING_GROUP / 64]; /* those like the one above */
} row_bits;

static void compare_row_plain(const uint32_t *row, const uint32_t *above, uint32_t from, uint32_t width, row_bits *b) {
    for (uint32_t x = from; x < width; ++x) {
        b->starts[x / 64U] |= (uint64_t)(x == 0U || row[x] != row[x - 1U]) << (x % 64U);
        b->known[x / 64U] |= (uint64_t)(row[x] == above[x]) << (x % 64U);
    }
}

#if TIT_VECTORS
TIT_AVX2 static inline uint64_t same_pixels(const uint32_t *a, const uint32_t *b) {
    const __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)a);
    const __m256i y = _mm256_loadu_si256((const __m256i *)(const void *)b);
    return (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(x, y)));
}

TIT_AVX2 static void compare_row_avx2(const uint32_t *row, const uint32_t *above, uint32_t width, row_bits *b) {
    enum { LANES = 8 };
    compare_row_plain(row, above, 0U, (width < LANES) ? width : LANES, b);
    uint32_t x = LANES;
    for (; x + LANES <= width; x += LANES) {
        b->starts[x / 64U] |= (same_pixels(row + x, row + x - 1) ^ 0xFFU) << (x % 64U);
        b->known[x / 64U] |= same_pixels(row + x, above + x) << (x % 64U);
    }
    compare_row_plain(row, above, x, width, b);
}
#endif

/* above is the row itself where there is none; then no bit of known counts. */
static void compare_row(const uint32_t *row, const uint32_t *above, uint32_t width, row_bits *b) {
    *b = (row_bits){0};
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        compare_row_avx2(row, above, width, b);
        return;
    }
#endif
    compare_row_plain(row, above, 0U, width, b);
}

/* The next pixel from x on that is unlike the one to its left, or the end of the row. */
static inline uint32_t next_start(const row_bits *b, uint32_t x, uint32_t width) {
    while (x < width) {
        const uint64_t rest = b->starts[x / 64U] >> (x % 64U);
        if (rest != 0U) {
            x += (uint32_t)__builtin_ctzll(rest);
            break;
        }
        x = (x / 64U + 1U) * 64U;
    }
    return (x < width) ? x : width;
}

/* Writes a place count times, and some behind them that do not matter yet, at most one less than FILLED. */
enum { FILLED = 8 };
static inline void fill_places(uint16_t *to, uint32_t place, uint32_t count) {
    const uint64_t four = place * UINT64_C(0x0001000100010001);
    const uint64_t words[FILLED / 4] = {four, four};
    for (uint32_t i = 0; i < count; i += FILLED) {
        memcpy(to + i, words, sizeof words);
    }
}

/* A row of a group as pixels; loaded has room for one. */
static const uint32_t *row_at(const tit_drawing *d, const group *g, uint32_t y, uint32_t *loaded) {
    if (d->cells != NULL) {
        return d->cells + (size_t)(g->y + y) * d->frame.width + g->x;
    }
    tit_load_pixels(d->view, g->x, g->y + y, g->width, loaded);
    return loaded;
}

/* How many rows from this one on are surely alike, this one among them. */
static uint32_t count_alike(const tit_drawing *d, const group *g, uint32_t y) {
    const tit_view *v = d->view;
    const uint8_t *row = (d->cells != NULL) ? (const uint8_t *)(d->cells + (size_t)(g->y + y) * d->frame.width + g->x)
                                            : v->pixels + (g->y + y) * v->stride + (size_t)g->x * v->bytes;
    const size_t stride = (d->cells != NULL) ? d->frame.width * sizeof *d->cells : v->stride;
    const size_t size = g->width * ((d->cells != NULL) ? sizeof *d->cells : (size_t)v->bytes);
    uint32_t count = 1;
    while (y + count < g->height && memcmp(row, row + count * stride, size) == 0) {
        count += 1U;
    }
    return count;
}

/* Whether so many pixels are unlike their left that looking for each colour takes less than finding those pixels. */
static bool is_busy(const row_bits *b, uint32_t width) {
    enum { BUSY_SHARE = 4 };
    uint32_t starts = 0;
    for (uint32_t i = 0; i < TIT_DRAWING_GROUP / 64; ++i) {
        starts += (uint32_t)__builtin_popcountll(b->starts[i]);
    }
    return starts * BUSY_SHARE > width;
}

/* Numbers the colours of a row that comes so many times, and returns false when memory runs out. */
static bool number_colours(tit_colours *colours, const uint32_t *row, const uint32_t *above, uint32_t width,
                           uint32_t times, uint16_t *to) {
    row_bits bits;
    compare_row(row, (above != NULL) ? above : row, width, &bits);
    if (is_busy(&bits, width)) {
        return tit_colours_add_row(colours, row, width, times, to);
    }
    for (uint32_t x = 0; x < width;) {
        const uint32_t end = next_start(&bits, x + 1U, width);
        const uint32_t uses = (end - x) * times;
        uint32_t number;
        if (above != NULL && (bits.known[x / 64U] >> (x % 64U) & 1U) != 0U) { /* which is known without a search */
            number = to[(ptrdiff_t)x - (ptrdiff_t)width];
            colours->uses[number] += uses;
        } else {
            number = tit_colours_add(colours, row[x], uses);
            if (number == UINT32_MAX) {
                return false;
            }
        }
        fill_places(to + x, number, end - x);
        x = end;
    }
    return true;
}

static bool is_alike(const group *g, uint32_t y) {
    return (g->alike[y / 64U] >> (y % 64U) & 1U) != 0U;
}

/* Numbers the colours of a group and turns its pixels into places in its palette. */
static bool find_places(coder *c, group *g) {
    tit_colours colours;
    uint32_t loaded[2][TIT_DRAWING_GROUP];
    const uint32_t *above = NULL;
    g->places = tit_new(((size_t)g->width * g->height + FILLED) * sizeof *g->places);
    uint16_t *place_of = tit_new(MAX_COLOURS * sizeof *place_of);
    bool ok = tit_colours_open(&colours) && g->places != NULL && place_of != NULL;
    for (uint32_t y = 0; ok && y < g->height;) {
        const uint32_t *row = row_at(c->drawing, g, y, loaded[(above == loaded[0]) ? 1 : 0]);
        const uint32_t times = count_alike(c->drawing, g, y);
        uint16_t *to = g->places + (size_t)y * g->width;
        ok = number_colours(&colours, row, above, g->width, times, to);
        for (uint32_t i = 1; i < times; ++i) {
            memcpy(to + (size_t)i * g->width, to, g->width * sizeof *to);
            g->alike[(y + i) / 64U] |= UINT64_C(1) << ((y + i) % 64U);
        }
        above = row;
        y += times;
        if (colours.count > MAX_COLOURS) {
            atomic_store(&c->fits, false);
            break;
        }
    }
    if (ok && atomic_load(&c->fits)) {
        ok = make_palette(c, g, &colours, place_of);
        for (uint32_t y = 0; ok && y < g->height; ++y) {
            uint16_t *places = g->places + (size_t)y * g->width;
            if (is_alike(g, y)) {
                memcpy(places, places - g->width, g->width * sizeof *places);
                continue;
            }
            for (uint32_t x = 0; x < g->width; ++x) {
                places[x] = place_of[places[x]];
            }
        }
    }
    tit_drop(place_of);
    tit_colours_close(&colours);
    return ok;
}

static inline uint32_t level_of(uint32_t place) {
    uint32_t level = 0;
    for (uint32_t i = 0; i < TIT_BOX_LEVELS - 1U; ++i) {
        level += (place > (uint32_t)tit_level_limits[i]) ? 1U : 0U;
    }
    return level;
}

static inline uint32_t box_of(uint32_t left, uint32_t up, uint32_t up_left, uint32_t up_right) {
    return (uint32_t)(left == up_left) | (uint32_t)(up_left == up) << 1U | (uint32_t)(up == up_right) << 2U |
           (level_of(left) + level_of(up) * TIT_BOX_LEVELS) << TIT_BOX_KIND_BITS;
}

static inline uint16_t same(uint16_t a, uint16_t b) {
    return (uint16_t)(a == b);
}

static inline uint16_t over(uint16_t a, uint16_t b) {
    return (uint16_t)(a > b);
}

/* The same as box_of in numbers of 16 bits, for all pixels between the first and the last one. */
static inline __attribute__((always_inline)) void find_inner_boxes(const tit_pixel_row *r, uint16_t *restrict boxes) {
    const uint16_t *restrict lefts = r->here;
    const uint16_t *restrict ups = r->above + 1;
    const uint16_t *restrict up_lefts = r->above;
    const uint16_t *restrict up_rights = r->above + 2;
    for (uint32_t i = 0; i + 2U < r->width; ++i) {
        const uint16_t left = lefts[i];
        const uint16_t up = ups[i];
        const uint16_t kind =
            (uint16_t)(same(left, up_lefts[i]) + 2U * same(up_lefts[i], up) + 4U * same(up, up_rights[i]));
        const uint16_t left_level =
            (uint16_t)(over(left, TIT_LIMIT_0) + over(left, TIT_LIMIT_1) + over(left, TIT_LIMIT_2) +
                       over(left, TIT_LIMIT_3) + over(left, TIT_LIMIT_4) + over(left, TIT_LIMIT_5) +
                       over(left, TIT_LIMIT_6));
        const uint16_t up_level =
            (uint16_t)(over(up, TIT_LIMIT_0) + over(up, TIT_LIMIT_1) + over(up, TIT_LIMIT_2) + over(up, TIT_LIMIT_3) +
                       over(up, TIT_LIMIT_4) + over(up, TIT_LIMIT_5) + over(up, TIT_LIMIT_6));
        boxes[i + 1U] = (uint16_t)(kind + left_level * TIT_BOX_KINDS + up_level * (TIT_BOX_KINDS * TIT_BOX_LEVELS));
    }
}

#if TIT_VECTORS
TIT_AVX2 static void find_inner_boxes_avx2(const tit_pixel_row *r, uint16_t *boxes) {
    find_inner_boxes(r, boxes);
}
#endif

static void find_boxes(const tit_pixel_row *r, uint16_t *boxes) {
    if (r->above == NULL || r->width < 3U) {
        for (uint32_t x = 0; x < r->width; ++x) {
            const tit_neighbours n = tit_look_around(r, x);
            boxes[x] = (uint16_t)box_of(n.left, n.up, n.up_left, n.up_right);
        }
        return;
    }
    for (uint32_t x = 0; x < r->width; x += r->width - 1U) {
        const tit_neighbours n = tit_look_around(r, x);
        boxes[x] = (uint16_t)box_of(n.left, n.up, n.up_left, n.up_right);
    }
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        find_inner_boxes_avx2(r, boxes);
        return;
    }
#endif
    find_inner_boxes(r, boxes);
}

static tit_pixel_row row_of(const group *g, uint32_t y) {
    const uint16_t *here = g->places + (size_t)y * g->width;
    return (tit_pixel_row){.here = here, .above = (y > 0U) ? here - g->width : NULL, .width = g->width};
}

/* Whether eight pixels are in the same box and have the same token with each guess. */
static bool is_even(const uint16_t *boxes, uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW], uint32_t x) {
    uint64_t v[2 + TIT_GUESSES];
    memcpy(v, boxes + x, 2U * sizeof *v);
    uint64_t unlike = (v[0] ^ v[1]) | (v[0] ^ (v[0] >> 16U | v[0] << 48U));
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        memcpy(&v[2U + i], tokens[i] + x, sizeof *v);
        unlike |= v[2U + i] ^ (v[2U + i] >> 8U | v[2U + i] << 56U);
    }
    return unlike == 0U;
}

/* Counts what the pixels of a row would be with each guess. Even stretches are counted at once, as others wait. */
static void count_row(tit_guess_counts *counts, const uint16_t *boxes, uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW],
                      uint32_t width) {
    enum { TOGETHER = 8 };
    for (uint32_t x = 0; x < width;) {
        const bool evenly = x + TOGETHER <= width && is_even(boxes, tokens, x);
        const uint32_t end = evenly || x + TOGETHER > width ? x + 1U : x + TOGETHER;
        for (; x < end; ++x) {
            tit_guess_counts *box = &counts[boxes[x]];
            for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
                const uint32_t token = tokens[i][x];
                box->of[i][(token < TIT_BOX_TOKENS) ? token : TIT_BOX_TOKENS - 1U] += evenly ? TOGETHER : 1U;
            }
        }
        x += evenly ? TOGETHER - 1U : 0U;
    }
}

static void read_group(void *context, uint32_t worker, uint32_t index) {
    coder *c = context;
    const uint32_t sum = tit_pool_sum_of(c->sums, c->count, worker, index);
    group *g = &c->groups[index];
    const tit_frame *f = &c->drawing->frame;
    g->x = index % c->columns * f->group_dim;
    g->y = index / c->columns * f->group_dim;
    g->width = (f->width - g->x < f->group_dim) ? f->width - g->x : f->group_dim;
    g->height = (f->height - g->y < f->group_dim) ? f->height - g->y : f->group_dim;
    uint16_t boxes[TIT_DRAWING_GROUP];
    tit_guess_counts *counts = c->counts[sum].boxes;
    if (!atomic_load(&c->fits) || !find_places(c, g)) {
        atomic_store(&c->failed, atomic_load(&c->fits));
        return;
    }
    for (uint32_t y = (1U + index) % c->step; atomic_load(&c->fits) && y < g->height; y += c->step) {
        const tit_pixel_row row = row_of(g, y);
        find_boxes(&row, boxes);
        uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW];
        tit_guess_tokens(&row, 0U, tokens);
        count_row(counts, boxes, tokens, g->width);
    }
}

/* Whether pixels take so many bits that hardly any copies pay, but in groups that repeat themselves. */
static bool is_dense(const coder *c) {
    const float own = (float)c->drawing->frame.width * (float)c->drawing->frame.height;
    const float area = (c->drawing->area > 0U) ? (float)c->drawing->area : own;
    return c->leaves.bits * own > (float)(DENSE_BITS * c->leaves.counted) * area;
}

/* Notes that a row costs what the one above it does, and returns the new sum. */
static uint32_t repeat_costs(uint32_t *spent, uint32_t width) {
    const uint32_t more = spent[0] - *(spent - width);
    for (uint32_t x = 1; x <= width; ++x) {
        spent[x] = *(spent + x - width) + more;
    }
    return spent[width];
}

/* Turns the pixels into symbols behind the palette's, and prices them where copies are looked for. */
static void number_pixels(const coder *c, const group *g, uint32_t *numbers, uint32_t *spent) {
    uint16_t ways[TIT_BOXES];
    uint16_t row_ways[TIT_DRAWING_GROUP];
    for (uint32_t box = 0; box < TIT_BOXES; ++box) {
        const uint8_t leaf = c->leaves.leaf_of[box];
        ways[box] = tit_way_of(FIRST_LEAF + (uint32_t)leaf, c->leaves.predictors[leaf]);
    }
    uint32_t sum = 0;
    for (uint32_t y = 0; y < g->height; ++y) {
        const size_t at = (size_t)y * g->width;
        const tit_pixel_row row = row_of(g, y);
        tit_symbol *symbols = g->symbols.items + g->symbols.count + at;
        if (y > 1U && is_alike(g, y) && is_alike(g, y - 1U)) { /* so all that is around each pixel is the same again */
            memcpy(symbols, symbols - g->width, g->width * sizeof *symbols);
            memcpy(numbers + at, numbers + at - g->width, g->width * sizeof *numbers);
            sum = (spent != NULL) ? repeat_costs(spent + at, g->width) : sum;
            continue;
        }
        find_boxes(&row, row_ways);
        for (uint32_t x = 0; x < g->width; ++x) {
            row_ways[x] = ways[row_ways[x]];
        }
        tit_number_row(&row, row_ways, 0U, numbers + at, symbols);
        if (spent != NULL) {
            sum = tit_sum_costs(symbols, g->width, c->leaves.costs, FIRST_LEAF, sum, spent + at);
            spent[at + g->width] = sum;
        }
    }
}

/* The samples that the colours of a stand-in stand for. The channels of keys are bytes then. */
static void look_up_keys(const coder *c, const tit_deep *deep, const uint64_t *keys, uint32_t count, int32_t *palette) {
    const uint32_t kept = c->drawing->frame.is_grey ? 1U : 3U;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t colour = 0;
        for (uint32_t channel = 0; channel < 4U; ++channel) {
            colour |= (uint32_t)tit_key_channel(keys[i], key_place(channel)) << (8U * channel);
        }
        int32_t samples[TIT_DEEP_CHANNELS];
        tit_deep_colour_samples(deep, colour, samples);
        for (uint32_t channel = 0; channel < c->channels; ++channel) {
            const bool is_alpha = channel == kept;
            const int32_t alpha = (c->drawing->cells != NULL) ? 0 : samples[3];
            palette[(size_t)channel * count + i] = is_alpha ? alpha : samples[channel];
        }
    }
}

static bool push_keys(const coder *c, tit_symbols *s, const uint64_t *keys, uint32_t count) {
    const tit_drawing *d = c->drawing;
    const tit_deep *deep = (d->cells != NULL) ? d->deep : d->view->deep;
    int32_t *palette = tit_new((size_t)count * c->channels * sizeof *palette);
    if (palette == NULL) {
        return false;
    }
    if (deep != NULL) {
        look_up_keys(c, deep, keys, count, palette);
    }
    for (uint32_t channel = 0; deep == NULL && channel < c->channels; ++channel) {
        for (uint32_t i = 0; i < count; ++i) {
            palette[(size_t)channel * count + i] = tit_key_channel(keys[i], key_place(channel));
        }
    }
    const bool ok = tit_push_palette(s, palette, count, c->channels);
    tit_drop(palette);
    return ok;
}

/* Writes the palette of a group, as colours or as places in the shared one. */
static bool push_colours(const coder *c, group *g) {
    if (c->shared.count == 0U) {
        return push_keys(c, &g->symbols, g->keys, g->colours);
    }
    uint32_t *places = tit_new(g->colours * sizeof *places);
    if (places == NULL) {
        return false;
    }
    tit_find_places(&c->shared, g->keys, g->colours, places);
    const bool ok = tit_push_places(&g->symbols, places, g->colours, TIT_PALETTE_CONTEXTS);
    tit_drop(places);
    return ok;
}

enum {
    STRETCH = 16, /* places that are compared at once */
    REPEAT_SHARE = 4, /* one in so many that repeats is worth a search for copies */
};

static bool is_same_stretch(const uint16_t *a, const uint16_t *b) {
    return memcmp(a, b, STRETCH * sizeof *a) == 0;
}

static bool is_flat_stretch(const uint16_t *places) {
    return memcmp(places, places + 1, (STRETCH - 1U) * sizeof *places) == 0;
}

/* Whether many of the stretches that begin at every sixteenth pixel have come before in the group. */
static bool has_known_stretches(const group *g) {
    enum { WORDS = STRETCH / 4, SLOT_BITS = 12 };
    uint32_t seen[1U << SLOT_BITS] = {0};
    uint32_t stretches = 0;
    uint32_t repeats = 0;
    for (uint32_t y = 0; y < g->height; ++y) {
        for (uint32_t x = 0; x + STRETCH <= g->width; x += STRETCH) {
            const uint16_t *places = g->places + (size_t)y * g->width + x;
            if (is_flat_stretch(places)) {
                continue;
            }
            uint64_t words[WORDS];
            memcpy(words, places, sizeof words);
            uint64_t hash = 0;
            for (uint32_t i = 0; i < WORDS; ++i) {
                hash = (hash ^ words[i]) * UINT64_C(0x9E3779B97F4A7C15);
                hash ^= hash >> 32U;
            }
            uint32_t *slot = &seen[(uint32_t)hash >> (32U - SLOT_BITS)];
            const uint32_t mark = (uint32_t)(hash >> 32U) | 1U;
            repeats += (*slot == mark) ? 1U : 0U;
            stretches += 1U;
            *slot = mark;
        }
    }
    return repeats * REPEAT_SHARE > stretches;
}

/* Whether many rows go on as they began, after any number of pixels. */
static bool has_periods(const group *g) {
    enum { APART = 16, LEAST = 2 };
    uint32_t rows = 0;
    uint32_t repeats = 0;
    for (uint32_t y = APART / 2U; y < g->height; y += APART) {
        const uint16_t *row = g->places + (size_t)y * g->width;
        rows += 1U;
        if (g->width < STRETCH || is_flat_stretch(row)) {
            continue;
        }
        uint32_t x = 1;
        while (x + STRETCH <= g->width && !(row[x] == row[0] && is_same_stretch(row, row + x))) {
            x += 1U;
        }
        repeats += (x + STRETCH <= g->width) ? 1U : 0U;
    }
    return repeats >= LEAST && repeats * REPEAT_SHARE > rows;
}

/* Stretches of a single place do not count: they take few bits anyway. */
static bool has_repeats(const group *g) {
    return has_known_stretches(g) || has_periods(g);
}

enum {
    ECHO_WIDTH = 8, /* pixels that have to come again */
    ECHO_SHARE_BITS = 4, /* one in 16 places is looked at */
    ECHO_MIX = INT32_C(-0x61C8864F), /* an odd factor that spreads what is multiplied */
};

/*
 * A bit for each pixel from x on, up to 64, that begins such a place: unlike its left, with one of the two unlike the
 * one above it, and chosen by both colours, so that all that are alike are, wherever they lie.
 */
static uint64_t find_changes_plain(const uint16_t *row, const uint16_t *above, uint32_t count) {
    uint64_t found = 0;
    for (uint32_t x = 0; x < count; ++x) {
        const uint16_t here = row[x];
        const uint16_t left = *(row + x - 1);
        const uint32_t pair = (uint32_t)here << 16U | left;
        const bool is_change = here != left && (here != above[x] || left != *(above + x - 1));
        found |= (uint64_t)(is_change && pair * (uint32_t)ECHO_MIX >> (32U - ECHO_SHARE_BITS) == 0U) << x;
    }
    return found;
}

#if TIT_VECTORS
TIT_AVX2 static uint64_t find_changes_avx2(const uint16_t *row, const uint16_t *above) {
    enum { LANES = 16 };
    const __m256i mix = _mm256_set1_epi32(ECHO_MIX);
    uint64_t found = 0;
    for (uint32_t x = 0; x < 64U; x += LANES) {
        const __m256i here = _mm256_loadu_si256((const __m256i *)(const void *)(row + x));
        const __m256i left = _mm256_loadu_si256((const __m256i *)(const void *)(row + x - 1));
        const __m256i is_up = _mm256_cmpeq_epi16(here, _mm256_loadu_si256((const __m256i *)(const void *)(above + x)));
        const __m256i is_up_left =
            _mm256_cmpeq_epi16(left, _mm256_loadu_si256((const __m256i *)(const void *)(above + x - 1)));
        const __m256i is_none = _mm256_or_si256(_mm256_cmpeq_epi16(here, left), _mm256_and_si256(is_up, is_up_left));
        if (_mm256_movemask_epi8(is_none) == -1) {
            continue;
        }
        const __m256i low =
            _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_unpacklo_epi16(left, here), mix), 32 - ECHO_SHARE_BITS);
        const __m256i high =
            _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_unpackhi_epi16(left, here), mix), 32 - ECHO_SHARE_BITS);
        const __m256i is_chosen = _mm256_cmpeq_epi16(_mm256_packus_epi32(low, high), _mm256_setzero_si256());
        const __m256i found_here = _mm256_andnot_si256(is_none, is_chosen);
        const __m128i bytes =
            _mm_packs_epi16(_mm256_castsi256_si128(found_here), _mm256_extracti128_si256(found_here, 1));
        found |= (uint64_t)(uint32_t)_mm_movemask_epi8(bytes) << x;
    }
    return found;
}
#endif

/* The same for up to 64 pixels behind so many others of the row, which are looked at again where they fill a vector. */
static uint64_t find_changes(const uint16_t *row, const uint16_t *above, uint32_t count, uint32_t before) {
#if TIT_VECTORS
    const uint32_t again = (count < 64U) ? 64U - count : 0U;
    if (before > again && tit_cpu_has_vectors()) {
        return find_changes_avx2(row - again, above - again) >> again;
    }
#else
    (void)before;
#endif
    return find_changes_plain(row, above, (count < 64U) ? count : 64U);
}

/* Whether some places where the drawing changes have come before in the group with what stands to their right. */
static bool has_echoes(const group *g) {
    enum { SLOT_BITS = 12, LEAST = 25 };
    uint32_t seen[1U << SLOT_BITS] = {0};
    uint32_t looks = 0;
    uint32_t echoes = 0;
    for (uint32_t y = 1; y < g->height && g->width >= ECHO_WIDTH; ++y) {
        const uint16_t *row = g->places + (size_t)y * g->width;
        const uint32_t end = g->width - ECHO_WIDTH + 1U;
        for (uint32_t from = 1; from < end; from += 64U) {
            for (uint64_t left = find_changes(row + from, row + from - g->width, end - from, from); left != 0U;
                 left &= left - 1U) {
                const uint16_t *at = row + from + (uint32_t)__builtin_ctzll(left);
                uint64_t words[2];
                memcpy(words, at, sizeof words);
                uint64_t hash = (words[0] ^ *(at - 1)) * UINT64_C(0x9E3779B97F4A7C15);
                hash = (hash ^ hash >> 32U ^ words[1]) * UINT64_C(0x9E3779B97F4A7C15);
                uint32_t *slot = &seen[hash >> (64U - SLOT_BITS)];
                const uint32_t mark = (uint32_t)hash | 1U;
                echoes += (*slot == mark) ? 1U : 0U;
                looks += 1U;
                *slot = mark;
            }
        }
    }
    return echoes * LEAST >= looks;
}

/* Numbers the shared palette as the first piece, and the groups as the others. */
static void number_piece(void *context, uint32_t worker, uint32_t index) {
    coder *c = context;
    tit_counts *counts = &c->symbol_counts[tit_pool_sum_of(c->symbol_sums, c->count + 1U, worker, index)];
    if (index == 0U) {
        c->palette.counts = counts;
        if (!push_keys(c, &c->palette, c->shared.keys, c->shared.count)) {
            atomic_store(&c->failed, true);
        }
        return;
    }
    group *g = &c->groups[index - 1U];
    const uint32_t count = g->width * g->height;
    const bool may_copy = is_dense(c) ? has_repeats(g) : has_echoes(g);
    uint32_t *numbers = tit_new((may_copy ? 2U * (size_t)count + 1U : (size_t)count) * sizeof *numbers);
    tit_copies copies = {0};
    g->symbols.counts = counts;
    bool ok = numbers != NULL && push_colours(c, g) && tit_symbols_reserve(&g->symbols, (size_t)count + 2U);
    if (ok) {
        uint32_t *spent = numbers + count;
        number_pixels(c, g, numbers, may_copy ? spent : NULL);
        ok = !may_copy || tit_find_copies(&copies, numbers, spent, count, false);
    }
    if (ok) {
        const uint32_t width = (g->colours > g->width) ? g->colours : g->width; /* of the widest channel */
        tit_keep_symbols(&g->symbols, count, &copies, FIRST_LEAF + c->leaves.count, width, NULL);
    } else {
        atomic_store(&c->failed, true);
    }
    tit_drop(copies.items);
    tit_drop(numbers);
}

/* Writes the pixels of all groups, each behind a header of its own, and beside them the shared palette, if any. */
static bool put_streams(coder *c) {
    tit_bits **out = tit_new(((size_t)c->count + 1U) * sizeof *out);
    const tit_symbols **symbols = tit_new(((size_t)c->count + 1U) * sizeof *symbols);
    bool ok = out != NULL && symbols != NULL;
    uint32_t count = 0;
    if (ok && c->palette.count > 0U) { /* often the longest one, so that it should not come last */
        out[count] = &c->front;
        symbols[count++] = &c->palette;
    }
    for (uint32_t i = 0; ok && i < c->count; ++i) {
        group *g = &c->groups[i];
        out[count] = &g->out;
        symbols[count++] = &g->symbols;
        ok = tit_bits_reserve(&g->out, 16U);
        if (ok) {
            tit_put_palette_header(&g->out, g->colours, (c->shared.count > 0U) ? 1U : c->channels);
        }
    }
    ok = ok && tit_put_all_streams(c->pool, out, &c->codes, symbols, count);
    for (uint32_t i = 0; ok && c->count > 1U && i < count; ++i) { /* a lone group goes on where the codes end */
        tit_align(out[i]);
    }
    tit_drop(out);
    tit_drop(symbols);
    return ok;
}

/* Starts the stream before those of the groups, which holds the shared palette or nothing. */
static void start_first_stream(coder *c) {
    if (c->shared.count > 0U) {
        tit_put_palette_header(&c->front, c->shared.count, c->channels);
        return;
    }
    tit_put(&c->front, 3U, 4U); /* the shared tree, default weights, no transforms */
    tit_put(&c->front, TIT_ANS_INITIAL, 32U); /* some readers want the state even of a stream without numbers */
    tit_align(&c->front);
}

/* The tree and the codes, and in a picture of several groups the start of the first stream behind them. */
static bool put_front(coder *c) {
    tit_bits *out = &c->front;
    const uint32_t contexts = FIRST_LEAF + c->leaves.count + 1U;
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    uint8_t *map = tit_new(TIT_TREE_LEAVES + 1U);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && map != NULL && tit_bits_reserve(out, 64U) &&
              tit_group_contexts(&c->codes, c->symbol_counts, contexts, true);
    if (ok) {
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, &c->tree, map, &leaves, scratch);
    }
    if (ok) {
        for (uint32_t i = 0; i < leaves; ++i) {
            map[i] = c->codes.map[map[i]];
        }
        map[leaves] = c->codes.map[contexts - 1U];
        const tit_stream_kind kind = {
            .map = map,
            .contexts = leaves + 1U,
            .has_copies = true,
            .config = tit_indexed_config,
        };
        ok = tit_put_codes(out, c->pool, &c->codes, c->symbol_counts, contexts, &kind, scratch) &&
             tit_bits_reserve(out, 64U);
    }
    if (ok && c->count > 1U) {
        start_first_stream(c);
    }
    tit_drop(map);
    tit_drop(scratch);
    return ok;
}

static bool grow_tree(coder *c) {
    const uint32_t root = tit_add_question(&c->tree, TIT_CHANNEL, 0);
    const tit_frame *f = &c->drawing->frame;
    const uint32_t allowed = tit_most_leaves((uint64_t)f->width * f->height * c->channels);
    uint16_t pixels = 0;
    if (!tit_grow_drawing_tree(&c->tree, &c->leaves, &pixels, c->pool, c->counts, c->sums, FIRST_LEAF,
                               allowed - OTHER_LEAVES)) {
        return false;
    }
    c->tree.nodes[root].data.question.above = pixels;
    if (c->shared.count > 0U) {
        const uint32_t stream = tit_add_question(&c->tree, TIT_STREAM, 0);
        c->tree.nodes[root].data.question.below = (uint16_t)stream;
        c->tree.nodes[stream].data.question.above = tit_add_place_leaves(&c->tree, TIT_PALETTE_CONTEXTS);
        c->tree.nodes[stream].data.question.below = tit_add_palette_leaves(&c->tree);
    } else {
        c->tree.nodes[root].data.question.below = tit_add_palette_leaves(&c->tree);
    }
    return true;
}

static bool add_frame(coder *c, tit_file *file) {
    tit_section *sections = tit_new(c->count * sizeof *sections);
    bool ok = sections != NULL && put_front(c) && put_streams(c);
    if (ok && c->count == 1U) {
        ok = tit_put_bits(&c->front, &c->groups[0].out);
        tit_align(&c->front);
    }
    if (!ok) {
        return false;
    }
    for (uint32_t i = 0; i < c->count; ++i) {
        sections[i] = (tit_section){c->groups[i].out.data, c->groups[i].out.len};
    }
    const tit_section front = {c->front.data, c->front.len};
    if (c->count == 1U) {
        sections[0] = front;
    }
    tit_frame frame = c->drawing->frame;
    frame.shared = front;
    frame.groups = sections;
    return tit_add_frame(file, &frame);
}

static void free_coder(coder *c) {
    for (uint32_t i = 0; c->groups != NULL && i < c->count; ++i) {
        group *g = &c->groups[i];
        tit_drop(g->places);
        tit_drop(g->keys);
        tit_drop(g->symbols.items);
    }
    tit_drop(c->groups);
    tit_drop(c->counts);
    tit_drop(c->symbol_counts);
    tit_drop_palette(&c->shared);
    tit_drop(c->palette.items);
    tit_free_codes(&c->codes);
    tit_drop(c);
}

/* Makes a shared palette where the groups have so many colours in common that it pays. */
static bool share_colours(coder *c) {
    uint64_t sum = 0;
    tit_key_list *lists = tit_new(c->count * sizeof *lists);
    if (lists == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < c->count; ++i) {
        lists[i] = (tit_key_list){.keys = c->groups[i].keys, .count = c->groups[i].colours};
        sum += c->groups[i].colours;
    }
    const bool ok = c->count == 1U || tit_join_palettes(&c->shared, c->pool, lists, c->count);
    tit_drop(lists);
    const uint64_t cost = (uint64_t)c->shared.count * COLOUR_BITS;
    if (c->shared.count > WIDE_COLOURS || cost > sum * SAVED_BITS) {
        c->shared.count = 0;
    }
    return ok;
}

/* Whether all pixels and palettes will take more than the limit, by the numbers that were counted. */
static bool is_beyond_limit(const coder *c) {
    enum {
        PALETTE_BITS = 10, /* at least, of a colour in the palette of a group */
        DENSE_TENTHS = 10, /* of the limit that an estimate must pass, where copies hardly help */
        TENTHS = 14, /* and where they may */
        SEARCHED = 8, /* groups */
    };
    const tit_frame *f = &c->drawing->frame;
    float bits = c->leaves.bits / (float)c->leaves.counted * (float)f->width * (float)f->height;
    for (uint32_t i = 0; i < c->count && c->shared.count == 0U; ++i) {
        bits += (float)(c->groups[i].colours * PALETTE_BITS);
    }
    const float limit = (float)c->drawing->limit * 8.0F / 10.0F;
    if (limit == 0.0F || bits <= limit * (float)(is_dense(c) ? DENSE_TENTHS : TENTHS)) {
        return false;
    }
    const uint32_t probes = (c->count < SEARCHED) ? c->count : SEARCHED;
    for (uint32_t i = 0; i < probes; ++i) {
        if (has_repeats(&c->groups[(uint64_t)i * c->count / probes])) {
            return false; /* copies may take much less */
        }
    }
    return true;
}

uint32_t tit_drawing_group_dim(uint32_t width, uint32_t height) {
    const uint64_t area = (uint64_t)width * height;
    return (area >= SMALL_GROUPS_FROM && area <= SMALL_GROUPS_TO) ? SMALL_GROUP : TIT_DRAWING_GROUP;
}

bool tit_add_drawing(tit_file *file, tit_pool *pool, const tit_drawing *drawing, bool *fits) {
    const tit_frame *f = &drawing->frame;
    coder *c = tit_new_zeroed(1, sizeof *c);
    if (c == NULL) {
        return false;
    }
    c->drawing = drawing;
    c->pool = pool;
    c->channels = tit_frame_channels(f);
    c->count = tit_frame_group_count(f);
    c->columns = (f->width + f->group_dim - 1U) / f->group_dim;
    c->step = 1U + (uint32_t)((uint64_t)f->width * f->height / COUNTED);
    c->step = (c->step > 16U) ? 16U : c->step;
    c->groups = tit_new_zeroed(c->count, sizeof *c->groups);
    c->sums = tit_pool_sums(pool, c->count);
    c->counts = tit_new_zeroed(c->sums, sizeof *c->counts);
    atomic_store(&c->fits, true);
    bool ok = c->groups != NULL && c->counts != NULL;
    if (ok) {
        tit_pool_run(pool, c->count, read_group, c);
        ok = !atomic_load(&c->failed);
    }
    *fits = atomic_load(&c->fits);
    if (ok && *fits) {
        ok = share_colours(c) && grow_tree(c);
        *fits = ok && !is_beyond_limit(c);
    }
    if (ok && *fits) {
        file->is_wide = file->is_wide || c->shared.count > TIT_NARROW_PALETTE;
        c->symbol_sums = tit_pool_sums(pool, c->count + 1U);
        c->symbol_counts = tit_new_zeroed(c->symbol_sums, sizeof *c->symbol_counts);
        ok = c->symbol_counts != NULL;
    }
    if (ok && *fits) {
        tit_pool_run(pool, c->count + 1U, number_piece, c);
        ok = !atomic_load(&c->failed);
        for (uint32_t i = 1; ok && i < c->symbol_sums; ++i) {
            tit_add_counts(c->symbol_counts, &c->symbol_counts[i], FIRST_LEAF + c->leaves.count + 1U);
        }
        ok = ok && add_frame(c, file);
    }
    free_coder(c);
    return ok;
}
