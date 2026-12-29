#include "prices.h"

#include "cells.h"
#include "cpu.h"

static tit_row_price price_row_plainly(const uint32_t *row, const uint32_t *above, uint32_t width, uint32_t left,
                                       uint32_t up_left) {
    tit_row_price price = {0};
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t up = (above != NULL) ? above[x] : 0U;
        price.evens += (uint32_t)(((row[x] ^ left) | (row[x] ^ up) | (row[x] ^ up_left)) == 0U);
        price.sum += tit_price_change(row[x], left, up, up_left);
        left = row[x];
        up_left = up;
    }
    return price;
}

#if TIT_X86

#include <immintrin.h>

/* Cells as numbers of 16 bits: red and blue side by side, and green twice. */
typedef struct wide_cells {
    __m256i red_blue;
    __m256i green;
} wide_cells;

TIT_AVX2 static inline wide_cells widen(__m256i cells) {
    const __m256i tops = _mm256_mullo_epi16(cells, _mm256_set1_epi32(32 << 16 | 128)); /* 9 bits each, on top */
    const __m256i green = _mm256_srai_epi32(_mm256_slli_epi32(cells, 14), 23);
    return (wide_cells){
        .red_blue = _mm256_srai_epi16(tops, 7),
        .green = _mm256_blend_epi16(green, _mm256_slli_epi32(green, 16), 0xAA),
    };
}

/* As tit_channel_change. */
TIT_AVX2 static inline __m256i find_change(__m256i cell, __m256i left, __m256i up, __m256i up_left) {
    const __m256i sum = _mm256_sub_epi16(_mm256_add_epi16(left, up), up_left);
    const __m256i low = _mm256_min_epi16(left, up);
    const __m256i high = _mm256_max_epi16(left, up);
    return _mm256_sub_epi16(cell, _mm256_min_epi16(_mm256_max_epi16(sum, low), high));
}

/* As tit_price_size, but for TIT_PRICE_LESS. */
TIT_AVX2 static inline __m256i price_sizes(__m256i sizes) {
    const __m256i bits = _mm256_castps_si256(_mm256_cvtepi32_ps(sizes));
    return _mm256_max_epi32(_mm256_srli_epi32(bits, TIT_PRICE_SHIFT),
                            _mm256_set1_epi32(TIT_PRICE_LESS + TIT_PRICE_LEAST));
}

TIT_AVX2 static tit_row_price price_row_avx2(const uint32_t *row, const uint32_t *above, uint32_t width,
                                             uint32_t before, uint32_t before_up) {
    const __m256i places = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i none = _mm256_setzero_si256();
    __m256i sums = none;
    __m256i evens = none;
    __m256i former = _mm256_set1_epi32((int32_t)before); /* the cells of the block before */
    __m256i former_up = _mm256_set1_epi32((int32_t)before_up);
    for (uint32_t x = 0; x < width; x += 8U) {
        const __m256i used = _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)(width - x)), places);
        const __m256i cell = _mm256_loadu_si256((const __m256i *)(const void *)(row + x));
        const __m256i up = (above != NULL) ? _mm256_loadu_si256((const __m256i *)(const void *)(above + x)) : none;
        const __m256i left = _mm256_alignr_epi8(cell, _mm256_permute2x128_si256(former, cell, 0x21), 12);
        const __m256i up_left = _mm256_alignr_epi8(up, _mm256_permute2x128_si256(former_up, up, 0x21), 12);
        former = cell;
        former_up = up;
        const __m256i unlike = _mm256_or_si256(
            _mm256_or_si256(_mm256_xor_si256(cell, left), _mm256_xor_si256(cell, up)), _mm256_xor_si256(cell, up_left));
        const wide_cells c = widen(cell);
        const wide_cells l = widen(left);
        const wide_cells u = widen(up);
        const wide_cells ul = widen(up_left);
        const __m256i green = find_change(c.green, l.green, u.green, ul.green);
        const __m256i red_blue = _mm256_sub_epi16(find_change(c.red_blue, l.red_blue, u.red_blue, ul.red_blue), green);
        const __m256i low = _mm256_set1_epi32(0xFFFF);
        const __m256i sizes = _mm256_abs_epi16(red_blue);
        const __m256i price =
            _mm256_add_epi32(_mm256_add_epi32(price_sizes(_mm256_and_si256(_mm256_abs_epi16(green), low)),
                                              price_sizes(_mm256_and_si256(sizes, low))),
                             price_sizes(_mm256_srli_epi32(sizes, 16)));
        sums = _mm256_add_epi32(sums, _mm256_and_si256(price, used));
        evens = _mm256_sub_epi32(evens, _mm256_and_si256(_mm256_cmpeq_epi32(unlike, none), used));
    }
    uint32_t sum[8];
    uint32_t even[8];
    _mm256_storeu_si256((__m256i *)(void *)sum, sums);
    _mm256_storeu_si256((__m256i *)(void *)even, evens);
    tit_row_price price = {.sum = 0U - width * 3U * (uint32_t)TIT_PRICE_LESS};
    for (uint32_t i = 0; i < 8U; ++i) {
        price.sum += sum[i];
        price.evens += even[i];
    }
    return price;
}

#endif

tit_row_price tit_price_row(const uint32_t *row, const uint32_t *above, uint32_t width, uint32_t left,
                            uint32_t up_left) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return price_row_avx2(row, above, width, left, up_left);
    }
#endif
    return price_row_plainly(row, above, width, left, up_left);
}
