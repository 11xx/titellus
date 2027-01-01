#include "words.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#include "cells.h"
#include "columns.h"
#include "cpu.h"
#include "deep.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    MIN_INK = 4, /* below which a word costs more to place than to leave */
    TILE_WIDTH = 256, /* of the parts that large and sparse words are cut into */
    TILE_HEIGHT = 128,
    STRIP = TILE_HEIGHT / 16, /* rows of a tile that are left alone together where they have no marks */
    FULL_CELLS = 1 << 20, /* that give all threads something to do */
    SPARSE = 24, /* a word may have this many cells for each mark, and some more */
    SPARSE_SLACK = 1024,
    DRAWING_PIXELS = 60000, /* in the box of a drawing, at least, */
    DRAWING_SHARE = 10, /* one in this many of which is marked */
    WORDS_AT_ONCE = 16,
    LONG_STRETCH = 16, /* pixels that pay for a call */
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
    const tit_maps *maps;
    bool reads_boxes; /* words whose marks have one base are read as boxes, the others mark by mark */
    band_words *per_band;
    uint32_t *numbers; /* the final word for each word of a band */
    glyph_list *lists; /* one for each batch of words */
    _Atomic uint16_t *marked; /* for each word, while large ones are cut: a bit for each strip of a tile with marks */
    _Atomic bool failed;
} search;

static uint32_t root_of(uint32_t *parents, uint32_t i) {
    while (parents[i] != i) {
        parents[i] = parents[parents[i]];
        i = parents[i];
    }
    return i;
}

/* Widens a word until it holds another; both have their far corner in place of a size. */
static void widen(tit_word *box, const tit_word *more) {
    box->x = (more->x < box->x) ? more->x : box->x;
    box->y = (more->y < box->y) ? more->y : box->y;
    box->width = (more->width > box->width) ? more->width : box->width;
    box->height = (more->height > box->height) ? more->height : box->height;
    box->ink += more->ink;
    box->is_mixed = box->is_mixed || more->is_mixed || more->base != box->base;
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
                own->words[own->count++] = (tit_word){.x = mark->x, .y = y, .base = mark->base, .region = mark->region};
            } else {
                mark->word = band->marks[root].word;
            }
            tit_word *w = &own->words[mark->word];
            w->x = (mark->x < w->x) ? mark->x : w->x;
            w->width = (mark->end > w->width) ? mark->end : w->width; /* the far corner for now */
            w->height = y + 1U;
            w->ink += mark->ink;
            w->is_mixed = w->is_mixed || mark->base != w->base;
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
    return w->region != 0U || (w->height <= TIT_MAX_WORD_HEIGHT && w->width < UINT16_MAX &&
                               cells <= (uint64_t)w->ink * SPARSE + SPARSE_SLACK);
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
                widen(&found->words[s->numbers[at]], w);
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
                    .is_mixed = true,
                    .taken = true,
                };
            }
        }
    }
    return true;
}

/* The tile of a large word that a place in one of its rows lies in. */
static const tit_word *find_tile(const tit_words *found, const tit_word *w, uint32_t x, uint32_t y) {
    const size_t row = (size_t)((y - w->y) / TILE_HEIGHT) * divide_up(w->width, TILE_WIDTH);
    return found->words + w->tiles + row + (x - w->x) / TILE_WIDTH;
}

/* Notes which strips of tiles the marks of a band lie in. */
static void look_for_tiles(void *context, uint32_t worker, uint32_t index) {
    const search *s = context;
    (void)worker;
    const tit_band *band = &s->bands[index];
    for (uint32_t row = 0; row < band->rows; ++row) {
        const uint32_t y = band->first + row;
        for (uint32_t i = tit_band_marks(band, row); i < band->mark_ends[row]; ++i) {
            const tit_mark *mark = &band->marks[i];
            const tit_word *w = &s->found->words[s->numbers[s->per_band[index].offset + mark->word]];
            if (w->tiles == 0U) {
                continue;
            }
            const uint16_t strip = (uint16_t)(1U << ((y - w->y) % TILE_HEIGHT / STRIP));
            const tit_word *last = find_tile(s->found, w, mark->end - 1U, y);
            for (const tit_word *tile = find_tile(s->found, w, mark->x, y); tile <= last; ++tile) {
                _Atomic uint16_t *marked = &s->marked[tile - s->found->words];
                if ((atomic_load_explicit(marked, memory_order_relaxed) & strip) == 0U) {
                    atomic_fetch_or_explicit(marked, strip, memory_order_relaxed);
                }
            }
        }
    }
}

/*
 * Cuts off the strips above and below the marks of each tile, and leaves tiles without any alone: a window's frame has
 * many. False when memory runs out.
 */
static bool trim_tiles(search *s, tit_pool *pool, uint32_t first) {
    tit_words *found = s->found;
    s->marked = tit_new_zeroed(found->count, sizeof *s->marked);
    if (s->marked == NULL) {
        return false;
    }
    tit_pool_run(pool, s->band_count, look_for_tiles, s);
    for (uint32_t i = first; i < found->count; ++i) {
        const uint32_t marked = atomic_load_explicit(&s->marked[i], memory_order_relaxed);
        tit_word *w = &found->words[i];
        w->taken = marked != 0U;
        if (w->taken) {
            const uint32_t above = (uint32_t)__builtin_ctz(marked) * STRIP;
            const uint32_t end = (32U - (uint32_t)__builtin_clz(marked)) * STRIP;
            w->height = ((end < w->height) ? end : w->height) - above;
            w->y += above;
        }
    }
    tit_drop(s->marked);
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
    const uint32_t count = found->count;
    if (!cut_large_words(found, tiles) || (found->count > count && !trim_tiles(s, pool, count))) {
        return false;
    }
    size_t cells = 0;
    uint32_t columns = 0;
    for (uint32_t i = 0; i < found->count; ++i) {
        tit_word *w = &found->words[i];
        w->cells = cells;
        w->columns = columns;
        if (w->taken && w->tiles == 0U && w->region == 0U) {
            cells += (size_t)w->width * w->height + ((w->width < TIT_BOX_STEP) ? TIT_BOX_STEP : 0U);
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

#if TIT_VECTORS
/* Makes cells of pixels, eight at a time, as long as no more than what is there is read. Returns how many. */
TIT_AVX2 static uint32_t spread_pixels_avx2(const uint8_t *from, uint32_t bytes, uint32_t count, uint32_t base,
                                            uint32_t *to) {
    enum { LANES = 8, READ_BEHIND = 2 /* pixels of three bytes */ };
    const __m256i tops = _mm256_set1_epi32(0x4020100); /* as in tit_spread_difference */
    const __m256i apart = _mm256_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1, //
                                           0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    const uint32_t needed = (bytes == 3U) ? LANES + READ_BEHIND : LANES;
    uint32_t i = 0;
    for (; i + needed <= count; i += LANES, from += (size_t)LANES * bytes) {
        const __m128i low = _mm_loadu_si128((const __m128i *)(const void *)from);
        const __m128i high = _mm_loadu_si128((const __m128i *)(const void *)(from + (size_t)(LANES / 2) * bytes));
        __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
        v = (bytes == 3U) ? _mm256_shuffle_epi8(v, apart) : v;
        const __m256i red = _mm256_and_si256(v, _mm256_set1_epi32(0xFF));
        const __m256i green = _mm256_and_si256(v, _mm256_set1_epi32(0xFF00));
        const __m256i blue = _mm256_and_si256(v, _mm256_set1_epi32(0xFF0000));
        const __m256i spread =
            _mm256_or_si256(_mm256_or_si256(red, _mm256_slli_epi32(green, 1)), _mm256_slli_epi32(blue, 2));
        const __m256i difference = _mm256_sub_epi32(_mm256_or_si256(spread, tops), _mm256_set1_epi32((int32_t)base));
        _mm256_storeu_si256((__m256i *)(void *)(to + i), _mm256_xor_si256(difference, tops));
    }
    return i;
}
#endif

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
    uint32_t i = 0;
#if TIT_VECTORS
    if (whole >= LONG_STRETCH && tit_cpu_has_vectors()) {
        i = spread_pixels_avx2(from, s->view->bytes, whole, base, to);
        from += (size_t)i * s->view->bytes;
    }
#endif
    for (; i < whole; ++i, from += s->view->bytes) {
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
            if (!w->taken || w->region != 0U || (s->reads_boxes && !w->is_mixed && w->tiles == 0U)) {
                continue;
            }
            if (w->tiles == 0U) {
                fill_stretch(s, mark, w, y, mark->x, mark->end);
                continue;
            }
            for (uint32_t x = mark->x; x < mark->end;) {
                const tit_word *tile = find_tile(s->found, w, x, y);
                const uint32_t end = (tile->x + tile->width < mark->end) ? tile->x + tile->width : mark->end;
                fill_stretch(s, mark, tile, y, x, end);
                x = end;
            }
        }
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
    g.hash &= TIT_KEPT_BITS;
    tit_glyph *grown = tit_grow(list->items, &list->capacity, list->count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    list->items = grown;
    list->items[list->count++] = g;
    return true;
}

/* The first mark of a row that ends behind a column. */
static const tit_mark *find_mark(const tit_mark *at, const tit_mark *end, uint32_t x) {
    while (at < end) {
        const tit_mark *middle = at + (end - at) / 2;
        if (middle->end <= x) {
            at = middle + 1;
        } else {
            end = middle;
        }
    }
    return at;
}

/* The first mark of a row that may lie in the box of a word, and the end of that row. */
static const tit_mark *first_mark(const search *s, const tit_word *w, uint32_t y, const tit_mark **end) {
    const tit_band *band = &s->bands[y / s->bands[0].rows];
    const uint32_t row = y - band->first;
    *end = band->marks + band->mark_ends[row];
    return find_mark(band->marks + tit_band_marks(band, row), *end, w->x);
}

/* Fills the cells of a word mark by mark. */
static void fill_word(const search *s, uint32_t index) {
    const tit_word *w = &s->found->words[index];
    memset(s->found->cells + w->cells, 0, (size_t)w->width * w->height * sizeof *s->found->cells);
    for (uint32_t y = w->y; y < w->y + w->height; ++y) {
        const tit_mark *end;
        for (const tit_mark *m = first_mark(s, w, y, &end); m < end && m->x < w->x + w->width; ++m) {
            if (m->word == index) {
                fill_stretch(s, m, w, y, m->x, m->end);
            }
        }
    }
}

/* Reads a word from its box, in which other marks lie too. */
static bool read_crowded_box(const search *s, uint32_t index, const tit_powers *powers) {
    enum { FIRST = 8, ROW = 5 }; /* bits before the box, and what a row takes in words */
    const tit_word *w = &s->found->words[index];
    uint64_t own[TIT_MAX_WORD_HEIGHT * ROW];
    if (w->width > (ROW - 1) * 64U) {
        return false;
    }
    memset(own, 0, (size_t)w->height * ROW * sizeof *own);
    for (uint32_t y = 0; y < w->height; ++y) {
        const tit_mark *end;
        uint64_t *row = own + (size_t)y * ROW;
        for (const tit_mark *m = first_mark(s, w, w->y + y, &end); m < end && m->x < w->x + w->width; ++m) {
            if (m->word != index) {
                continue;
            }
            const uint32_t last = m->end - w->x + FIRST - 1U;
            uint32_t x = m->x - w->x + FIRST;
            for (; x / 64U < last / 64U; x = (x / 64U + 1U) * 64U) {
                row[x / 64U] |= ~UINT64_C(0) << (x % 64U);
            }
            row[x / 64U] |= ~UINT64_C(0) << (x % 64U) & ~UINT64_C(0) >> (63U - last % 64U);
        }
    }
    const tit_box_bits bits = {.rows = own, .stride = ROW, .first = FIRST, .are_marks = true};
    return tit_read_box(s->found, w, &bits, powers);
}

/* Finds the cells and the columns of a word. */
static void read_word(const search *s, uint32_t index, const tit_powers *powers) {
    const tit_word *w = &s->found->words[index];
    if (s->reads_boxes && !w->is_mixed) {
        const uint32_t before = (w->x > 0U) ? (w->x - 1U) / 64U : 0U;
        const tit_box_bits bits = {
            .rows = s->maps->ground + w->y * s->maps->words + before,
            .stride = s->maps->words,
            .first = w->x - before * 64U,
        };
        if (tit_read_box(s->found, w, &bits, powers) || read_crowded_box(s, index, powers)) {
            return;
        }
        fill_word(s, index);
    }
    tit_read_columns(s->found, w, powers);
}

/* Cuts words into glyphs, which the search finds in the picture, or without one are there with all their cells. */
static bool index_words(const search *s, const tit_words *found, uint32_t first, uint32_t end, glyph_list *list) {
    tit_powers powers;
    tit_set_powers(&powers);
    bool ok = true;
    for (uint32_t i = first; ok && i < end; ++i) {
        const tit_word *w = &found->words[i];
        if (!w->taken || w->region != 0U || w->tiles != 0U) {
            continue;
        }
        if (s != NULL) {
            read_word(s, i, &powers);
        } else {
            tit_read_columns(found, w, &powers);
        }
        const tit_column *columns = found->columns + w->columns;
        uint32_t start = UINT32_MAX;
        for (uint32_t x = 0; ok && x <= w->width; ++x) {
            const bool blank = x == w->width || columns[x].end == 0U;
            if (!blank) {
                start = (start == UINT32_MAX) ? x : start;
            } else if (start != UINT32_MAX) {
                ok = add_glyph(list, (tit_glyph){.word = i, .x = start, .width = x - start}, columns);
                start = UINT32_MAX;
            }
        }
    }
    return ok;
}

bool tit_index_words(tit_words *words, uint32_t first, uint32_t end, size_t *glyph_capacity) {
    glyph_list list = {.items = words->glyphs, .capacity = *glyph_capacity, .count = words->glyph_count};
    const bool ok = index_words(NULL, words, first, end, &list);
    words->glyphs = list.items;
    words->glyph_count = list.count;
    *glyph_capacity = list.capacity;
    return ok;
}

static void cut_words(void *context, uint32_t worker, uint32_t index) {
    search *s = context;
    (void)worker;
    const uint32_t first = index * WORDS_AT_ONCE;
    const uint32_t end = (first + WORDS_AT_ONCE < s->found->count) ? first + WORDS_AT_ONCE : s->found->count;
    if (!index_words(s, s->found, first, end, &s->lists[index])) {
        atomic_store(&s->failed, true);
    }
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
                    const tit_maps *maps, tit_regions *drawings) {
    search s = {
        .found = found,
        .bands = bands,
        .band_count = band_count,
        .view = view,
        .maps = maps,
        .reads_boxes = tit_can_read_boxes(view),
    };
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
