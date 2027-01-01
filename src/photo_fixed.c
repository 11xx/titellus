#include "photo_fixed.h"

#include <stdlib.h>

#include "cpu.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

const uint8_t tit_inner_limits[TIT_INNER_LIMITS] = {1, 4, 14};
const uint8_t tit_outer_limits[TIT_OUTER_LIMITS] = {2, 9};

static uint32_t level_of(int32_t slope, int32_t other, const uint8_t *limits, uint32_t count) {
    const int32_t steepest = (abs(slope) > abs(other)) ? abs(slope) : abs(other);
    uint32_t level = 0;
    for (uint32_t i = 0; i < count; ++i) {
        level += (steepest > limits[i]) ? 1U : 0U;
    }
    return level;
}

/* One sample, with the stand-ins that the format prescribes at the edges. */
static void describe(tit_fixed_row *row, const int16_t *at, const int16_t *up, uint32_t x, uint32_t width) {
    const int32_t w = (x > 0U) ? at[x - 1U] : (up != NULL) ? up[0] : 0;
    const int32_t n = (up != NULL) ? up[x] : w;
    const int32_t nw = (x > 0U && up != NULL) ? up[x - 1U] : w;
    const int32_t ne = (x + 1U < width && up != NULL) ? up[x + 1U] : n;
    const int32_t ww = (x > 1U) ? at[x - 2U] : w;
    const int32_t low = (w < n) ? w : n;
    const int32_t high = (w < n) ? n : w;
    const int32_t sloped = w + n - nw;
    row->errors[x] = (int16_t)(at[x] - ((sloped < low) ? low : (sloped > high) ? high : sloped));
    row->levels[x] = (uint16_t)(level_of(w - nw, nw - n, tit_inner_limits, TIT_INNER_LIMITS) +
                                level_of(n - ne, w - ww, tit_outer_limits, TIT_OUTER_LIMITS));
}

#if TIT_VECTORS
TIT_AVX2 static inline __m256i load(const int16_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

/* The sizes of two times sixteen slopes, as far as a byte holds them: the steeper one of each two, in both halves. */
TIT_AVX2 static inline __m256i steeper(__m256i slopes, __m256i others) {
    const __m256i sizes = _mm256_packus_epi16(_mm256_abs_epi16(slopes), _mm256_abs_epi16(others));
    return _mm256_max_epu8(sizes, _mm256_shuffle_epi32(sizes, 0x4E));
}

/* A row that has one above it. May write as much behind it as a vector holds. */
TIT_AVX2 static void describe_fast(tit_fixed_row *row, const int16_t *at, const int16_t *up, uint32_t width) {
    static_assert(TIT_INNER_LIMITS == 3 && TIT_OUTER_LIMITS == 2, "the tables count these limits, which are below 15");
    const __m256i inner = _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 0, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3));
    const __m256i outer = _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2));
    const __m256i most = _mm256_set1_epi8(15);
    for (uint32_t x = 0; x < width; x += 16U) {
        const __m256i w = load(at + x - 1U);
        const __m256i n = load(up + x);
        const __m256i nw = load(up + x - 1U);
        __m256i ww = load(at + x - 2U);
        if (x == 0U) {
            ww = _mm256_insert_epi16(ww, at[0], 1); /* the second pixel has one pixel to its left, not two */
        }
        const __m256i down = _mm256_sub_epi16(nw, n);
        const __m256i sloped = _mm256_sub_epi16(w, down);
        const __m256i guess =
            _mm256_max_epi16(_mm256_min_epi16(sloped, _mm256_max_epi16(w, n)), _mm256_min_epi16(w, n));
        _mm256_storeu_si256((__m256i *)(void *)(row->errors + x), _mm256_sub_epi16(load(at + x), guess));

        const __m256i near = steeper(_mm256_sub_epi16(w, nw), down);
        const __m256i far = steeper(_mm256_sub_epi16(n, load(up + x + 1U)), _mm256_sub_epi16(w, ww));
        const __m256i levels = _mm256_add_epi8(_mm256_shuffle_epi8(inner, _mm256_min_epu8(near, most)),
                                               _mm256_shuffle_epi8(outer, _mm256_min_epu8(far, most)));
        _mm256_storeu_si256((__m256i *)(void *)(row->levels + x), _mm256_unpacklo_epi8(levels, _mm256_setzero_si256()));
    }
}
#endif

void tit_fixed_describe(tit_fixed_row *row, int16_t *at, int16_t *up, bool is_first, uint32_t width, bool plain) {
#if TIT_VECTORS
    if (!plain && !is_first) {
        up[width] = up[width - 1U];
        up[-1] = up[0];
        at[-1] = up[0];
        at[-2] = up[0];
        describe_fast(row, at, up, width);
        return;
    }
#endif
    (void)plain;
    for (uint32_t x = 0; x < width; ++x) {
        describe(row, at, is_first ? NULL : up, x, width);
    }
}
