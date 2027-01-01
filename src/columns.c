#include "columns.h"

#include <string.h>

#include "cpu.h"
#include "deep.h"

/* Odd numbers, and their inverses in 32 bits. */
static const uint32_t power_a_step = 0x2C9277B5U;
static const uint32_t power_b_step = 0x5F356495U;
static const uint32_t inverse_a_step = 0xCC2BFE9DU;
static const uint32_t inverse_b_step = 0x32C446BDU;

/* What the cells and their sums are mixed with. */
#define MIX_CELL 0x9E3779B1U
#define MIX_SUM 0x85EBCA77U

void tit_set_powers(tit_powers *p) {
    p->a[0] = 1;
    p->b[0] = 1;
    p->inverse_a[0] = 1;
    p->inverse_b[0] = 1;
    for (uint32_t i = 1; i < TIT_MAX_WORD_HEIGHT; ++i) {
        p->a[i] = p->a[i - 1U] * power_a_step;
        p->b[i] = p->b[i - 1U] * power_b_step;
        p->inverse_a[i] = p->inverse_a[i - 1U] * inverse_a_step;
        p->inverse_b[i] = p->inverse_b[i - 1U] * inverse_b_step;
    }
}

/*
 * What is known of some columns side by side: two sums over the cells of each, a cell times a power that depends on its
 * row, and where the cells lie that are not 0.
 */
typedef struct column_sums {
    uint32_t a[TIT_BOX_STEP];
    uint32_t b[TIT_BOX_STEP];
    uint32_t tops[TIT_BOX_STEP];
    uint32_t ends[TIT_BOX_STEP];
    uint32_t ink[TIT_BOX_STEP];
} column_sums;

/* With the inverse of the power of their first row, sums do not depend on where that is. */
static void put_columns(tit_column *columns, const column_sums *sums, const tit_powers *powers, uint32_t from,
                        uint32_t end) {
    for (uint32_t i = from; i < end; ++i) {
        const uint32_t top = (sums->ends[i] > 0U) ? sums->tops[i] : 0U;
        const uint64_t a = sums->a[i] * powers->inverse_a[top];
        const uint32_t b = sums->b[i] * powers->inverse_b[top];
        columns[i] = (tit_column){
            .hash = (a << 32U | b) & TIT_KEPT_BITS,
            .top = (uint16_t)top,
            .end = (uint16_t)sums->ends[i],
            .ink = sums->ink[i],
        };
    }
}

static inline __attribute__((always_inline)) void sum_columns(column_sums *restrict sums, const uint32_t *cells,
                                                              uint32_t stride, uint32_t height, uint32_t width,
                                                              const tit_powers *powers) {
    column_sums s = {0};
    for (uint32_t y = 0; y < height; ++y, cells += stride) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t v = cells[x];
            const uint32_t mixed = (v * MIX_CELL) ^ (v * MIX_CELL) >> 15U;
            const uint32_t full = (v != 0U) ? UINT32_MAX : 0U;
            s.a[x] += mixed * powers->a[y];
            s.b[x] += (mixed * MIX_SUM ^ mixed >> 13U) * powers->b[y];
            s.ends[x] = (s.ends[x] & ~full) | ((y + 1U) & full);
            s.tops[x] += (s.ends[x] == 0U) ? 1U : 0U;
            s.ink[x] -= full;
        }
    }
    *sums = s;
}

#if TIT_VECTORS

#include "vectors.h"

TIT_AVX2 static void sum_columns_avx2(column_sums *sums, const uint32_t *cells, uint32_t stride, uint32_t height,
                                      const tit_powers *powers) {
    sum_columns(sums, cells, stride, height, TIT_BOX_STEP, powers);
}

/* The sums of a block of columns while they grow row by row. */
typedef struct sum_lanes {
    __m256i a;
    __m256i b;
    __m256i tops;
    __m256i ends;
    __m256i blank; /* less one for each cell that is 0 */
} sum_lanes;

/* Eight pixels with a fourth byte of 0. No byte beside them is read. */
TIT_AVX2 static inline __m256i load_pixels(const uint8_t *from, uint32_t bytes) {
    if (bytes == 4U) {
        return _mm256_and_si256(_mm256_loadu_si256((const __m256i *)(const void *)from), _mm256_set1_epi32(0xFFFFFF));
    }
    const __m256i order = _mm256_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1, /* and above it */
                                           4, 5, 6, -1, 7, 8, 9, -1, 10, 11, 12, -1, 13, 14, 15, -1);
    const __m256i low = _mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)from));
    const __m128i high = _mm_loadu_si128((const __m128i *)(const void *)(from + 8));
    return _mm256_shuffle_epi8(_mm256_inserti128_si256(low, high, 1), order);
}

/* tit_spread_pixel, by adding what lies above the first channel to itself, and then what lies above the second. */
TIT_AVX2 static inline __m256i spread_pixels(__m256i pixels) {
    const __m256i twice = _mm256_add_epi32(pixels, _mm256_and_si256(pixels, _mm256_set1_epi32(0xFFFF00)));
    return _mm256_add_epi32(twice, _mm256_and_si256(twice, _mm256_set1_epi32(0x1FE0000)));
}

/* Adds a row of cells to the sums, and returns which of them are 0. */
TIT_AVX2 static inline __m256i add_lanes(sum_lanes *s, __m256i cells, const tit_powers *powers, uint32_t y) {
    const __m256i product = _mm256_mullo_epi32(cells, _mm256_set1_epi32((int32_t)MIX_CELL));
    const __m256i mixed = _mm256_xor_si256(product, _mm256_srli_epi32(product, 15));
    const __m256i again =
        _mm256_xor_si256(_mm256_mullo_epi32(mixed, _mm256_set1_epi32((int32_t)MIX_SUM)), _mm256_srli_epi32(mixed, 13));
    const __m256i none = _mm256_setzero_si256();
    const __m256i blank = _mm256_cmpeq_epi32(cells, none);
    s->a = _mm256_add_epi32(s->a, _mm256_mullo_epi32(mixed, _mm256_set1_epi32((int32_t)powers->a[y])));
    s->b = _mm256_add_epi32(s->b, _mm256_mullo_epi32(again, _mm256_set1_epi32((int32_t)powers->b[y])));
    s->ends = _mm256_max_epu32(s->ends, _mm256_andnot_si256(blank, _mm256_set1_epi32((int32_t)y + 1)));
    s->tops = _mm256_sub_epi32(s->tops, _mm256_cmpeq_epi32(s->ends, none));
    s->blank = _mm256_add_epi32(s->blank, blank);
    return blank;
}

TIT_AVX2 static inline void store_lanes(column_sums *sums, const sum_lanes *s, uint32_t height) {
    _mm256_storeu_si256((__m256i *)(void *)sums->a, s->a);
    _mm256_storeu_si256((__m256i *)(void *)sums->b, s->b);
    _mm256_storeu_si256((__m256i *)(void *)sums->tops, s->tops);
    _mm256_storeu_si256((__m256i *)(void *)sums->ends, s->ends);
    _mm256_storeu_si256((__m256i *)(void *)sums->ink, _mm256_add_epi32(s->blank, _mm256_set1_epi32((int32_t)height)));
}

/* A block of eight columns of a word, some of which may lie behind its end. */
typedef struct block {
    const uint8_t *pixels;
    size_t stride;
    const uint8_t *bits; /* the byte before the one that holds the bit of the last column */
    size_t bit_stride;
    uint32_t shift; /* of the first column's bit from there */
    uint32_t *cells;
    uint32_t cell_stride;
    uint32_t height;
    uint32_t used; /* columns */
    uint32_t base;
} block;

/*
 * Writes the cells of a block and sums them up. The bits tell the ground, and the block is only good when all of that
 * has the word's base, which is what this returns. Or they tell the word's own marks, and all else is left out.
 */
TIT_AVX2 static inline __attribute__((always_inline)) bool read_block(const block *b, uint32_t bytes, bool is_masked,
                                                                      const tit_powers *powers, column_sums *sums) {
    const __m256i tops = _mm256_set1_epi32(0x4020100); /* as in tit_spread_difference */
    const __m256i less = _mm256_sub_epi32(tops, _mm256_set1_epi32((int32_t)tit_spread_pixel(b->base)));
    const __m256i places = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i used = _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)b->used), places);
    const __m256i flags = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
    sum_lanes s = {0};
    uint32_t others = 0;
    for (uint32_t y = 0; y < b->height; ++y) {
        const __m256i pixels = spread_pixels(load_pixels(b->pixels + y * b->stride, bytes));
        const __m256i change = _mm256_xor_si256(_mm256_add_epi32(pixels, less), tops);
        uint16_t near;
        memcpy(&near, b->bits + y * b->bit_stride, sizeof near);
        const uint32_t bits = (uint32_t)near >> b->shift;
        const __m256i own = _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32((int32_t)bits), flags), flags);
        const __m256i cells = _mm256_and_si256(change, is_masked ? own : used);
        _mm256_storeu_si256((__m256i *)(void *)(b->cells + (size_t)y * b->cell_stride), cells);
        const __m256i blank = add_lanes(&s, cells, powers, y);
        others |= is_masked ? 0U : bits & ~(uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(blank));
    }
    store_lanes(sums, &s, b->height);
    return (others & 0xFFU) == 0U;
}

typedef bool (*block_reader)(const block *b, const tit_powers *powers, column_sums *sums);

TIT_AVX2 static bool read_threes(const block *b, const tit_powers *powers, column_sums *sums) {
    return read_block(b, 3U, false, powers, sums);
}

TIT_AVX2 static bool read_fours(const block *b, const tit_powers *powers, column_sums *sums) {
    return read_block(b, 4U, false, powers, sums);
}

TIT_AVX2 static bool read_masked_threes(const block *b, const tit_powers *powers, column_sums *sums) {
    return read_block(b, 3U, true, powers, sums);
}

TIT_AVX2 static bool read_masked_fours(const block *b, const tit_powers *powers, column_sums *sums) {
    return read_block(b, 4U, true, powers, sums);
}

/* The marked pixels in the box of a word. */
TIT_AVX2 static uint32_t count_marked(const tit_word *w, const tit_box_bits *bits) {
    const uint32_t end = (bits->first + w->width - 1U) / 64U;
    const uint64_t behind = ~UINT64_C(0) << (bits->first % 64U);
    const uint64_t before = ~UINT64_C(0) >> (63U - (bits->first + w->width - 1U) % 64U);
    uint32_t count = 0;
    for (uint32_t y = 0; y < w->height; ++y) {
        const uint64_t *row = bits->rows + y * bits->stride;
        for (uint32_t i = bits->first / 64U; i <= end; ++i) {
            const uint64_t seen =
                ((i == bits->first / 64U) ? behind : ~UINT64_C(0)) & ((i == end) ? before : ~UINT64_C(0));
            count += (uint32_t)__builtin_popcountll(~row[i] & seen);
        }
    }
    return count;
}

#endif

void tit_read_columns(const tit_words *found, const tit_word *w, const tit_powers *powers) {
    const uint32_t *cells = found->cells + w->cells;
    tit_column *columns = found->columns + w->columns;
    column_sums sums;
    uint32_t x = 0;
#if TIT_VECTORS
    for (; tit_cpu_has_vectors() && x + TIT_BOX_STEP <= w->width; x += TIT_BOX_STEP) {
        sum_columns_avx2(&sums, cells + x, w->width, w->height, powers);
        put_columns(columns + x, &sums, powers, 0U, TIT_BOX_STEP);
    }
#endif
    for (; x < w->width; x += TIT_BOX_STEP) {
        const uint32_t count = (w->width - x < TIT_BOX_STEP) ? w->width - x : TIT_BOX_STEP;
        sum_columns(&sums, cells + x, w->width, w->height, count, powers);
        put_columns(columns + x, &sums, powers, 0U, count);
    }
}

bool tit_can_read_boxes(const tit_view *view) {
#if TIT_VECTORS
    const bool are_differences = view->deep == NULL || view->deep->scale > 0; /* and not names */
    return are_differences && tit_cpu_has_vectors() && view->width >= TIT_BOX_STEP;
#else
    (void)view;
    return false;
#endif
}

bool tit_read_box(const tit_words *found, const tit_word *w, const tit_box_bits *bits, const tit_powers *powers) {
#if TIT_VECTORS
    static const block_reader readers[2][2] = {{read_threes, read_fours}, {read_masked_threes, read_masked_fours}};
    const tit_view *v = found->view;
    const block_reader read = readers[bits->are_marks ? 1 : 0][(v->bytes == 4U) ? 1 : 0];
    if (bits->first == 0U || w->x + TIT_BOX_STEP > v->width || (!bits->are_marks && count_marked(w, bits) != w->ink)) {
        return false;
    }
    bool is_plain = true;
    for (uint32_t x = 0; is_plain && x < w->width; x += TIT_BOX_STEP) {
        /* The last block ends with the word, and goes over some columns once more. */
        const uint32_t at = (x + TIT_BOX_STEP > w->width && x > 0U) ? w->width - TIT_BOX_STEP : x;
        const uint32_t byte = (bits->first + at + TIT_BOX_STEP - 1U) / 8U - 1U;
        const block b = {
            .pixels = v->pixels + w->y * v->stride + (size_t)(w->x + at) * v->bytes,
            .stride = v->stride,
            .bits = (const uint8_t *)bits->rows + byte,
            .bit_stride = bits->stride * sizeof *bits->rows,
            .shift = bits->first + at - byte * 8U,
            .cells = found->cells + w->cells + at,
            .cell_stride = w->width,
            .height = w->height,
            .used = (w->width < TIT_BOX_STEP) ? w->width : TIT_BOX_STEP,
            .base = w->base,
        };
        column_sums sums;
        is_plain = read(&b, powers, &sums);
        put_columns(found->columns + w->columns + at, &sums, powers, x - at, b.used);
    }
    return is_plain;
#else
    (void)found;
    (void)w;
    (void)bits;
    (void)powers;
    return false;
#endif
}
