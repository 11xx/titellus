#include "photo_pairs_rows.h"

#include <stdlib.h>

#include "cpu.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

static int32_t error_at(const tit_channel_rows *r, ptrdiff_t x) {
    const int32_t left = r->at[x - 1];
    const int32_t up = r->up[x];
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    const int32_t sloped = left + up - r->up[x - 1];
    return r->at[x] - ((sloped < low) ? low : (sloped > high) ? high : sloped);
}

static uint32_t level_of(uint32_t size, const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    uint32_t level = 0;
    for (uint32_t i = 0; i < TIT_PAIR_LEVELS - 1U; ++i) {
        level += (size > limits[i]) ? 1U : 0U;
    }
    return level;
}

static uint32_t larger(uint32_t a, uint32_t b) {
    return (a > b) ? a : b;
}

static void describe_plainly(tit_pair_row *row, const tit_channel_rows rows[TIT_PAIR_CHANNELS], uint32_t from,
                             uint32_t width) {
    const int16_t *up = rows[0].up;
    for (ptrdiff_t x = (ptrdiff_t)from; x < (ptrdiff_t)width; ++x) {
        const uint32_t beside = larger((uint32_t)abs(up[x - 1] - up[x]), (uint32_t)abs(up[x] - up[x + 1]));
        const uint32_t slope = larger(beside, (uint32_t)abs(up[x] - rows[0].over[x]));
        const int32_t error = error_at(&rows[0], x);
        const int32_t first = error_at(&rows[1], x);
        const int32_t second = error_at(&rows[2], x);
        const int32_t half = TIT_PAIR_SIDE / 2;
        const bool is_near = first >= -half && first < half && second >= -half && second < half;
        const uint32_t level = level_of((uint32_t)abs(error), tit_pair_error_limits);
        row->chief[x] =
            (uint16_t)(level_of(slope, tit_pair_slope_limits) << TIT_PHOTO_NUMBER_BITS | tit_pack_signed(error));
        row->places[x] =
            is_near ? (uint16_t)(level << TIT_PAIR_PLACE_BITS | tit_pair_place(first, second)) : (uint16_t)TIT_PAIR_FAR;
        row->errors[0][x] = (int16_t)first;
        row->errors[1][x] = (int16_t)second;
        row->has_zeros = row->has_zeros || (first == 0 && second == 0);
    }
}

#if TIT_VECTORS
enum { LANES = 16 };

TIT_AVX2 static inline __attribute__((always_inline)) __m256i load(const int16_t *at) {
    return _mm256_loadu_si256((const __m256i *)(const void *)at);
}

TIT_AVX2 static inline __attribute__((always_inline)) void store(void *at, __m256i v) {
    _mm256_storeu_si256((__m256i *)at, v);
}

TIT_AVX2 static inline __attribute__((always_inline)) __m256i errors_at(const tit_channel_rows *r, uint32_t x) {
    const __m256i left = load(r->at + x - 1);
    const __m256i up = load(r->up + x);
    const __m256i sloped = _mm256_sub_epi16(_mm256_add_epi16(left, up), load(r->up + x - 1));
    const __m256i guess =
        _mm256_max_epi16(_mm256_min_epi16(left, up), _mm256_min_epi16(sloped, _mm256_max_epi16(left, up)));
    return _mm256_sub_epi16(load(r->at + x), guess);
}

TIT_AVX2 static inline __attribute__((always_inline)) __m256i gap(__m256i a, __m256i b) {
    return _mm256_abs_epi16(_mm256_sub_epi16(a, b));
}

/* Levels, each limit that is exceeded being one more. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i levels_of(__m256i sizes,
                                                                        const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    __m256i levels = _mm256_setzero_si256();
    for (uint32_t i = 0; i < TIT_PAIR_LEVELS - 1U; ++i) {
        levels = _mm256_sub_epi16(levels, _mm256_cmpgt_epi16(sizes, _mm256_set1_epi16(limits[i])));
    }
    return levels;
}

/* As many whole vectors as there are. Returns how many pixels these are. */
TIT_AVX2 static uint32_t describe_fast(tit_pair_row *row, const tit_channel_rows rows[TIT_PAIR_CHANNELS],
                                       uint32_t width) {
    const __m256i half = _mm256_set1_epi16(TIT_PAIR_SIDE / 2);
    const __m256i outside = _mm256_set1_epi16(-TIT_PAIR_SIDE);
    const __m256i zero = _mm256_setzero_si256();
    __m256i zeros = zero;
    uint32_t x = 0;
    for (; x + LANES <= width; x += LANES) {
        const __m256i up = load(rows[0].up + x);
        const __m256i beside = _mm256_max_epi16(gap(up, load(rows[0].up + x - 1)), gap(up, load(rows[0].up + x + 1)));
        const __m256i slopes = _mm256_max_epi16(beside, gap(up, load(rows[0].over + x)));
        const __m256i error = errors_at(&rows[0], x);
        const __m256i number = _mm256_xor_si256(_mm256_add_epi16(error, error), _mm256_srai_epi16(error, 15));
        const __m256i slope_levels = levels_of(slopes, tit_pair_slope_limits);
        store(row->chief + x, _mm256_or_si256(_mm256_slli_epi16(slope_levels, TIT_PHOTO_NUMBER_BITS), number));
        const __m256i first = errors_at(&rows[1], x);
        const __m256i second = errors_at(&rows[2], x);
        store(row->errors[0] + x, first);
        store(row->errors[1] + x, second);
        zeros = _mm256_or_si256(zeros, _mm256_cmpeq_epi16(_mm256_or_si256(first, second), zero));
        const __m256i a = _mm256_add_epi16(first, half);
        const __m256i b = _mm256_add_epi16(second, half);
        const __m256i is_far = _mm256_xor_si256(
            _mm256_cmpeq_epi16(_mm256_and_si256(_mm256_or_si256(a, b), outside), zero), _mm256_set1_epi16(-1));
        const __m256i levels = levels_of(_mm256_abs_epi16(error), tit_pair_error_limits);
        const __m256i place = _mm256_or_si256(_mm256_slli_epi16(a, TIT_PAIR_BITS), b);
        store(row->places + x,
              _mm256_blendv_epi8(_mm256_or_si256(_mm256_slli_epi16(levels, TIT_PAIR_PLACE_BITS), place),
                                 _mm256_set1_epi16(TIT_PAIR_FAR), is_far));
    }
    row->has_zeros = row->has_zeros || _mm256_testz_si256(zeros, zeros) == 0;
    return x;
}
#endif

void tit_pair_describe(tit_pair_row *row, const tit_channel_rows rows[TIT_PAIR_CHANNELS], uint32_t width, bool plain) {
    uint32_t done = 0;
    row->has_zeros = false;
#if TIT_VECTORS
    if (!plain) {
        done = describe_fast(row, rows, width);
    }
#else
    (void)plain;
#endif
    describe_plainly(row, rows, done, width);
}

uint32_t tit_pair_level(uint32_t chief) {
    return level_of((chief % TIT_PHOTO_NUMBERS + 1U) / 2U, tit_pair_error_limits);
}
