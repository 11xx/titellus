#include "words.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#include "cpu.h"
#include "deep.h"
#include "memory.h"

enum {
    MAX_HEIGHT = 400,
    MIN_INK = 4, /* below which a word costs more to place than to leave */
    TILE_WIDTH = 256, /* of the parts that large and sparse words are cut into */
    TILE_HEIGHT = 128,
    FULL_CELLS = 1 << 20, /* that give all threads something to do */
    SPARSE = 24, /* a word may have this many cells for each mark, and some more */
    SPARSE_SLACK = 1024,
    DRAWING_PIXELS = 60000, /* in the box of a drawing, at least, */
    DRAWING_SHARE = 10, /* one in this many of which is marked */
    WORDS_AT_ONCE = 64,
    TANGLED = 4, /* cells for each pixel of the picture; pages of text have fewer than one */
};

static const uint64_t MOST_CELLS = UINT32_MAX / 2U; /* so that columns and words can be counted in 32 bits */

/* The words of one band before those that go on in the next are joined. */
typedef struct band_words {
    tit_word *words;
    size_t capacity;
    uint32_t count;
    uint32_t offset; /* of its first word among those of all bands */
} band_words;

typedef struct glyph_list {
    tit_glyph *items;
    size_t capacity;
    size_t count;
} glyph_list;

typedef struct search {
    tit_words *found;
    tit_band *bands;
    uint32_t band_count;
    const tit_view *view;
    band_words *per_band;
    uint32_t *numbers; /* the final word for each word of a band */
    glyph_list *lists; /* one for each batch of words */
    _Atomic bool failed;
} search;

static uint32_t root_of(uint32_t *parents, uint32_t i) {
    while (parents[i] != i) {
        parents[i] = parents[parents[i]];
        i = parents[i];
    }
    return i;
}

/* Widens a box until it holds another; both have their far corner in place of a size. */
static void widen(tit_word *box, uint32_t x, uint32_t y, uint32_t end, uint32_t bottom, uint32_t ink) {
    box->x = (x < box->x) ? x : box->x;
    box->y = (y < box->y) ? y : box->y;
    box->width = (end > box->width) ? end : box->width;
    box->height = (bottom > box->height) ? bottom : box->height;
    box->ink += ink;
}

static void number_band(void *context, uint32_t worker, uint32_t index) {
    search *s = context;
    (void)worker;
    tit_band *band = &s->bands[index];
    band_words *own = &s->per_band[index];
    for (uint32_t row = 0; row < band->rows; ++row) {
        const uint32_t y = band->first + row;
        for (uint32_t i = tit_band_marks(band, row); i < band->mark_ends[row]; ++i) {
            tit_mark *mark = &band->marks[i];
            const uint32_t root = root_of(band->parents, i);
            if (root == i) {
                tit_word *grown = tit_grow(own->words, &own->capacity, own->count + 1U, sizeof *grown);
                if (grown == NULL) {
                    atomic_store(&s->failed, true);
                    return;
                }
                own->words = grown;
                mark->word = own->count;
                own->words[own->count++] = (tit_word){.x = UINT32_MAX, .y = UINT32_MAX, .region = mark->region};
            } else {
                mark->word = band->marks[root].word;
            }
            widen(&own->words[mark->word], mark->x, y, mark->end, y + 1U, mark->end - mark->x);
        }
    }
}

/* Joins words over the border between two bands. */
static void join_bands(search *s, uint32_t upper) {
    const tit_band *a = &s->bands[upper];
    const tit_band *b = &s->bands[upper + 1U];
    uint32_t up = tit_band_marks(a, a->rows - 1U);
    const uint32_t up_end = a->mark_ends[a->rows - 1U];
    for (uint32_t i = 0; i < b->mark_ends[0]; ++i) {
        const tit_mark *low = &b->marks[i];
        while (up < up_end && a->marks[up].end < low->x) {
            up += 1U;
        }
        for (uint32_t k = up; k < up_end && a->marks[k].x <= low->end; ++k) {
            if (a->marks[k].region == low->region) {
                const uint32_t x = root_of(s->numbers, s->per_band[upper].offset + a->marks[k].word);
                const uint32_t y = root_of(s->numbers, s->per_band[upper + 1U].offset + low->word);
                s->numbers[(x < y) ? y : x] = (x < y) ? x : y;
            }
        }
    }
}

/* Whether a word is compact enough to be looked at as a whole. */
static bool is_compact(const tit_word *w) {
    const uint64_t cells = (uint64_t)w->width * w->height;
    return w->region != 0U ||
           (w->height <= MAX_HEIGHT && w->width < UINT16_MAX && cells <= (uint64_t)w->ink * SPARSE + SPARSE_SLACK);
}

static bool list_drawings(const tit_words *found, tit_regions *drawings) {
    for (uint32_t i = 0; i < found->count; ++i) {
        const tit_word *w = &found->words[i];
        const uint64_t area = (uint64_t)w->width * w->height;
        if (w->region != 0U || area < DRAWING_PIXELS || (uint64_t)w->ink * DRAWING_SHARE < area) {
            continue;
        }
        tit_region box = {.x = w->x, .y = w->y, .width = w->width, .height = w->height};
        if (!tit_sort_region(&box, found->view)) {
            return false;
        }
        if (!box.is_map) {
            continue;
        }
        tit_region *grown = tit_grow(drawings->items, &drawings->capacity, drawings->count + 1U, sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        drawings->items = grown;
        grown[drawings->count++] = box;
    }
    return true;
}

static uint32_t divide_up(uint32_t v, uint32_t by) {
    return (v + by - 1U) / by;
}

/* Gives the words of the bands their final numbers and boxes. */
static bool number_words(search *s) {
    tit_words *found = s->found;
    uint32_t total = 0;
    for (uint32_t b = 0; b < s->band_count; ++b) {
        s->per_band[b].offset = total;
        total += s->per_band[b].count;
    }
    s->numbers = tit_new((total + 1U) * sizeof *s->numbers);
    found->words = tit_new((total + 1U) * sizeof *found->words);
    if (s->numbers == NULL || found->words == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < total; ++i) {
        s->numbers[i] = i;
    }
    for (uint32_t b = 0; b + 1U < s->band_count; ++b) {
        join_bands(s, b);
    }
    for (uint32_t b = 0; b < s->band_count; ++b) {
        for (uint32_t i = 0; i < s->per_band[b].count; ++i) {
            const uint32_t at = s->per_band[b].offset + i;
            const tit_word *w = &s->per_band[b].words[i];
            if (s->numbers[at] == at) {
                found->words[found->count] = *w;
                s->numbers[at] = found->count++;
            } else {
                s->numbers[at] = s->numbers[s->numbers[at]];
                widen(&found->words[s->numbers[at]], w->x, w->y, w->width, w->height, w->ink);
            }
        }
    }
    for (uint32_t i = 0; i < found->count; ++i) {
        found->words[i].width -= found->words[i].x;
        found->words[i].height -= found->words[i].y;
    }
    return true;
}

/* Chooses the words that are worth it, and counts the tiles that those have which are not compact. */
static void take_words(tit_words *found, uint64_t *tiles) {
    const uint64_t area = (uint64_t)found->view->width * found->view->height;
    uint64_t cells = 0;
    *tiles = 0;
    for (uint32_t i = 0; i < found->count; ++i) {
        tit_word *w = &found->words[i];
        w->taken = w->ink >= MIN_INK && (w->height > 1U || w->region != 0U);
        cells += (w->taken && w->region == 0U) ? (uint64_t)w->width * w->height : 0U;
        if (w->taken && !is_compact(w)) {
            *tiles += (uint64_t)divide_up(w->width, TILE_WIDTH) * divide_up(w->height, TILE_HEIGHT);
        }
    }
    const uint64_t most = (area <= MOST_CELLS / TANGLED) ? area * TANGLED : MOST_CELLS;
    found->is_tangled = cells > most || found->count + *tiles > MOST_CELLS;
}

/* Cuts words that are not compact into tiles, which are words of their own behind all others. */
static bool cut_large_words(tit_words *found, uint64_t tiles) {
    const uint32_t count = found->count;
    uint32_t total = count;
    for (uint32_t i = 0; i < count; ++i) {
        tit_word *w = &found->words[i];
        if (w->taken && !is_compact(w)) {
            w->tiles = total;
            total += divide_up(w->width, TILE_WIDTH) * divide_up(w->height, TILE_HEIGHT);
        }
    }
    assert(total == count + tiles);
    tit_word *words = tit_resize(found->words, ((size_t)total + 1U) * sizeof *words);
    if (words == NULL) {
        return false;
    }
    found->words = words;
    found->count = total;
    for (uint32_t i = 0; i < count; ++i) {
        const tit_word w = words[i];
        tit_word *tile = words + w.tiles;
        for (uint32_t y = 0; w.tiles != 0U && y < w.height; y += TILE_HEIGHT) {
            for (uint32_t x = 0; x < w.width; x += TILE_WIDTH) {
                *tile++ = (tit_word){
                    .x = w.x + x,
                    .y = w.y + y,
                    .width = (w.width - x < TILE_WIDTH) ? w.width - x : TILE_WIDTH,
                    .height = (w.height - y < TILE_HEIGHT) ? w.height - y : TILE_HEIGHT,
                    .taken = true,
                };
            }
        }
    }
    return true;
}

/* Gives every word its place among the cells and columns, unless they are tangled. */
static bool settle_words(search *s, tit_pool *pool) {
    tit_words *found = s->found;
    uint64_t tiles;
    take_words(found, &tiles);
    if (found->is_tangled) {
        return true;
    }
    if (!cut_large_words(found, tiles)) {
        return false;
    }
    size_t cells = 0;
    uint32_t columns = 0;
    for (uint32_t i = 0; i < found->count; ++i) {
        tit_word *w = &found->words[i];
        w->cells = cells;
        w->columns = columns;
        if (w->taken && w->tiles == 0U && w->region == 0U) {
            cells += (size_t)w->width * w->height;
            columns += w->width;
        }
    }
    if (cells > FULL_CELLS) {
        tit_pool_widen(pool);
    }
    found->cells = tit_new_zeroed(cells + TIT_CELLS_BEHIND, sizeof *found->cells);
    found->columns = tit_new(((size_t)columns + 1U) * sizeof *found->columns);
    return found->cells != NULL && found->columns != NULL;
}

/* The same where cells are names. */
static void fill_deep_stretch(const search *s, uint32_t base, uint32_t y, uint32_t x, uint32_t end, uint32_t *to) {
    uint32_t last = base; /* neighbours are often alike */
    uint32_t cell = 0U;
    for (uint32_t i = 0; i < end - x; ++i) {
        const uint32_t pixel = tit_view_pixel(s->view, x + i, y);
        if (pixel != last) {
            last = pixel;
            cell = tit_deep_cell(s->view->deep, pixel, base);
        }
        to[i] = cell;
    }
}

/* Fills the cells of a stretch of a row. */
static void fill_stretch(const search *s, const tit_mark *mark, const tit_word *w, uint32_t y, uint32_t x,
                         uint32_t end) {
    const uint32_t base = tit_spread_pixel(mark->base);
    uint32_t *to = s->found->cells + w->cells + (size_t)(y - w->y) * w->width + (x - w->x);
    if (s->view->deep != NULL) {
        fill_deep_stretch(s, mark->base, y, x, end, to);
        return;
    }
    const uint8_t *from = s->view->pixels + y * s->view->stride + (size_t)x * s->view->bytes;
    const bool is_last = y + 1U == s->view->height && end == s->view->width; /* no byte lies behind the last pixel */
    const uint32_t whole = (s->view->bytes == 3U && is_last) ? end - x - 1U : end - x;
    for (uint32_t i = 0; i < whole; ++i, from += s->view->bytes) {
        uint32_t pixel;
        memcpy(&pixel, from, sizeof pixel);
        to[i] = tit_spread_difference(tit_spread_pixel(pixel), base);
    }
    if (whole < end - x) {
        to[whole] = tit_spread_difference(tit_spread_pixel(tit_view_pixel(s->view, end - 1U, y)), base);
    }
}

static void fill_cells(void *context, uint32_t worker, uint32_t index) {
    search *s = context;
    (void)worker;
    tit_band *band = &s->bands[index];
    for (uint32_t row = 0; row < band->rows; ++row) {
        const uint32_t y = band->first + row;
        for (uint32_t i = tit_band_marks(band, row); i < band->mark_ends[row]; ++i) {
            tit_mark *mark = &band->marks[i];
            mark->word = s->numbers[s->per_band[index].offset + mark->word];
            const tit_word *w = &s->found->words[mark->word];
            if (!w->taken || w->region != 0U) {
                continue;
            }
            if (w->tiles == 0U) {
                fill_stretch(s, mark, w, y, mark->x, mark->end);
                continue;
            }
            const tit_word *row_tiles =
                s->found->words + w->tiles + (size_t)((y - w->y) / TILE_HEIGHT) * divide_up(w->width, TILE_WIDTH);
            for (uint32_t x = mark->x; x < mark->end;) {
                const tit_word *tile = &row_tiles[(x - w->x) / TILE_WIDTH];
                const uint32_t end = (tile->x + tile->width < mark->end) ? tile->x + tile->width : mark->end;
                fill_stretch(s, mark, tile, y, x, end);
                x = end;
            }
        }
    }
}

/*
 * What is known of the columns of a word: two sums over the cells of each, a cell times a power that depends on its
 * row, and where the cells lie that are not 0. The memory for all is one piece.
 */
typedef struct column_sums {
    uint32_t *a;
    uint32_t *b;
    uint32_t *tops;
    uint32_t *ends;
    uint32_t *ink;
} column_sums;

enum {
    SUMS = 5, /* arrays in column_sums */
};

/* Odd numbers, and their inverses in 32 bits. */
static const uint32_t power_a_step = 0x2C9277B5U;
static const uint32_t power_b_step = 0x5F356495U;
/* Hashes only hint at what is alike. A test build keeps next to nothing of them, so that they are often wrong. */
#ifdef TIT_WEAK_HASHES
static const uint64_t kept_bits = 3;
#else
static const uint64_t kept_bits = UINT64_MAX;
#endif

static const uint32_t inverse_a = 0xCC2BFE9DU;
static const uint32_t inverse_b = 0x32C446BDU;

/* Adds a row of cells to the sums. */
static inline __attribute__((always_inline)) void add_row(const column_sums *sums, const uint32_t *restrict cells,
                                                          uint32_t width, uint32_t y, uint32_t power_a,
                                                          uint32_t power_b) {
    uint32_t *restrict a = sums->a;
    uint32_t *restrict b = sums->b;
    uint32_t *restrict tops = sums->tops;
    uint32_t *restrict ends = sums->ends;
    uint32_t *restrict ink = sums->ink;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t v = cells[x];
        const uint32_t mixed = (v * 0x9E3779B1U) ^ (v * 0x9E3779B1U) >> 15U;
        a[x] += mixed * power_a;
        b[x] += (mixed * 0x85EBCA77U ^ mixed >> 13U) * power_b;
        const uint32_t full = (v != 0U) ? UINT32_MAX : 0U;
        tops[x] = (ends[x] == 0U) ? y : tops[x];
        ends[x] = (ends[x] & ~full) | ((y + 1U) & full);
        ink[x] -= full;
    }
}

static inline __attribute__((always_inline)) void add_rows(const column_sums *sums, const uint32_t *cells,
                                                           const tit_word *w) {
    uint32_t power_a = 1;
    uint32_t power_b = 1;
    for (uint32_t y = 0; y < w->height; ++y) {
        add_row(sums, cells + (size_t)y * w->width, w->width, y, power_a, power_b);
        power_a *= power_a_step;
        power_b *= power_b_step;
    }
}

#if TIT_X86
TIT_AVX2 static void add_rows_avx2(const column_sums *sums, const uint32_t *cells, const tit_word *w) {
    add_rows(sums, cells, w);
}
#endif

/* The powers of the inverses, with which sums do not depend on the row that they begin on. */
typedef struct inverses {
    uint32_t a[MAX_HEIGHT];
    uint32_t b[MAX_HEIGHT];
} inverses;

static void set_inverses(inverses *v) {
    v->a[0] = 1;
    v->b[0] = 1;
    for (uint32_t i = 1; i < MAX_HEIGHT; ++i) {
        v->a[i] = v->a[i - 1U] * inverse_a;
        v->b[i] = v->b[i - 1U] * inverse_b;
    }
}

static void read_columns(const tit_words *found, const tit_word *w, const inverses *powers, uint32_t *memory) {
    memset(memory, 0, (size_t)w->width * SUMS * sizeof *memory);
    const column_sums sums = {
        .a = memory,
        .b = memory + w->width,
        .tops = memory + 2U * (size_t)w->width,
        .ends = memory + 3U * (size_t)w->width,
        .ink = memory + 4U * (size_t)w->width,
    };
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        add_rows_avx2(&sums, found->cells + w->cells, w);
    } else {
        add_rows(&sums, found->cells + w->cells, w);
    }
#else
    add_rows(&sums, found->cells + w->cells, w);
#endif
    tit_column *columns = found->columns + w->columns;
    for (uint32_t x = 0; x < w->width; ++x) {
        const uint32_t end = sums.ends[x];
        const uint32_t top = (end > 0U) ? sums.tops[x] : 0U;
        columns[x] = (tit_column){
            .hash = ((uint64_t)(sums.a[x] * powers->a[top]) << 32U | sums.b[x] * powers->b[top]) & kept_bits,
            .top = (uint16_t)top,
            .end = (uint16_t)end,
            .ink = sums.ink[x],
        };
    }
}

static bool add_glyph(glyph_list *list, tit_glyph g, const tit_column *columns) {
    uint32_t top = UINT32_MAX;
    uint32_t end = 0;
    for (uint32_t i = 0; i < g.width; ++i) {
        const tit_column *c = &columns[g.x + i];
        top = (c->top < top) ? c->top : top;
        end = (c->end > end) ? c->end : end;
        g.ink += c->ink;
    }
    g.top = top;
    g.height = end - top;
    g.hash = g.width;
    for (uint32_t i = 0; i < g.width; ++i) {
        const tit_column *c = &columns[g.x + i];
        g.hash = (g.hash ^ (c->hash + (c->top - top) * UINT64_C(0xD6E8FEB86659FD93))) * UINT64_C(0x9E3779B97F4A7C15);
        g.hash ^= g.hash >> 32U;
    }
    g.hash &= kept_bits;
    tit_glyph *grown = tit_grow(list->items, &list->capacity, list->count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    list->items = grown;
    list->items[list->count++] = g;
    return true;
}

/* Cuts a batch of words into glyphs. */
static void cut_words(void *context, uint32_t worker, uint32_t index) {
    search *s = context;
    (void)worker;
    tit_words *found = s->found;
    inverses powers;
    set_inverses(&powers);
    uint32_t *memory = NULL;
    size_t capacity = 0;
    const uint32_t end = ((index + 1U) * WORDS_AT_ONCE < found->count) ? (index + 1U) * WORDS_AT_ONCE : found->count;
    for (uint32_t i = index * WORDS_AT_ONCE; i < end; ++i) {
        const tit_word *w = &found->words[i];
        if (!w->taken || w->region != 0U || w->tiles != 0U) {
            continue;
        }
        uint32_t *grown = tit_grow(memory, &capacity, (size_t)w->width * SUMS, sizeof *grown);
        if (grown == NULL) {
            atomic_store(&s->failed, true);
            break;
        }
        memory = grown;
        read_columns(found, w, &powers, memory);
        const tit_column *columns = found->columns + w->columns;
        uint32_t start = UINT32_MAX;
        for (uint32_t x = 0; x <= w->width; ++x) {
            const bool blank = x == w->width || columns[x].end == 0U;
            if (!blank) {
                start = (start == UINT32_MAX) ? x : start;
            } else if (start != UINT32_MAX) {
                if (!add_glyph(&s->lists[index], (tit_glyph){.word = i, .x = start, .width = x - start}, columns)) {
                    atomic_store(&s->failed, true);
                }
                start = UINT32_MAX;
            }
        }
    }
    tit_drop(memory);
}

static bool gather_glyphs(search *s, uint32_t batches) {
    tit_words *found = s->found;
    size_t total = 0;
    for (uint32_t i = 0; i < batches; ++i) {
        total += s->lists[i].count;
    }
    found->glyphs = tit_new((total + 1U) * sizeof *found->glyphs);
    if (found->glyphs == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < batches; ++i) {
        if (s->lists[i].count > 0U) {
            memcpy(found->glyphs + found->glyph_count, s->lists[i].items, s->lists[i].count * sizeof *found->glyphs);
            found->glyph_count += s->lists[i].count;
        }
    }
    return true;
}

bool tit_find_words(tit_words *found, tit_pool *pool, tit_band *bands, uint32_t band_count, const tit_view *view,
                    tit_regions *drawings) {
    search s = {.found = found, .bands = bands, .band_count = band_count, .view = view};
    uint32_t batches = 0;
    found->view = view;
    s.per_band = tit_new_zeroed(band_count, sizeof *s.per_band);
    bool ok = s.per_band != NULL;
    if (ok) {
        tit_pool_run(pool, band_count, number_band, &s);
        ok = !atomic_load(&s.failed) && number_words(&s) && (drawings == NULL || list_drawings(found, drawings));
    }
    bool goes_on = drawings == NULL || drawings->count == 0U;
    if (ok && goes_on) {
        ok = settle_words(&s, pool);
        goes_on = !found->is_tangled;
    }
    if (ok && goes_on) {
        tit_pool_run(pool, band_count, fill_cells, &s);
        batches = (found->count + WORDS_AT_ONCE - 1U) / WORDS_AT_ONCE;
        s.lists = tit_new_zeroed(batches + 1U, sizeof *s.lists);
        ok = s.lists != NULL;
    }
    if (ok && goes_on) {
        tit_pool_run(pool, batches, cut_words, &s);
        ok = !atomic_load(&s.failed) && gather_glyphs(&s, batches);
    }
    for (uint32_t i = 0; s.lists != NULL && i < batches; ++i) {
        tit_drop(s.lists[i].items);
    }
    for (uint32_t i = 0; s.per_band != NULL && i < band_count; ++i) {
        tit_drop(s.per_band[i].words);
    }
    tit_drop(s.lists);
    tit_drop(s.per_band);
    tit_drop(s.numbers);
    return ok;
}

void tit_free_words(tit_words *found) {
    tit_drop(found->words);
    tit_drop(found->cells);
    tit_drop(found->columns);
    tit_drop(found->glyphs);
    *found = (tit_words){0};
}
