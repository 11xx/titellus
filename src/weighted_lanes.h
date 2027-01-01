#ifndef TIT_WEIGHTED_LANES_H
#define TIT_WEIGHTED_LANES_H

#include "inverses.h"
#include "vectors.h"

#if TIT_VECTORS

/*
 * 1 << TIT_INVERSE_BITS divided by numbers from 1 to TIT_INVERSES, rounded down. For other numbers it gives anything. A
 * float holds every quotient closely enough; on ARM, where divisions wait for each other, a table takes half the time.
 */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i tit_invert_lanes(__m256i by) {
#if TIT_ARM
    const __m256i place =
        _mm256_and_si256(_mm256_sub_epi32(by, _mm256_set1_epi32(1)), _mm256_set1_epi32(TIT_INVERSES - 1));
    return _mm256_i32gather_epi32((const int *)(const void *)tit_weighted_inverses, place, sizeof(uint32_t));
#else
    return _mm256_cvttps_epi32(_mm256_div_ps(_mm256_set1_ps(1 << TIT_INVERSE_BITS), _mm256_cvtepi32_ps(by)));
#endif
}

/*
 * The place of the highest bit of numbers that are not 0, less the one of the smallest that comes. They are below
 * 1 << 24 or have no second highest bit, so that no float is rounded up to the next power of two.
 */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i tit_logarithms_above(__m256i v, int32_t least) {
#if TIT_ARM
    const uint32x4_t most = vdupq_n_u32((uint32_t)(31 - least));
    return (__m256i){(__m128i)vsubq_u32(most, vclzq_u32((uint32x4_t)v.low)),
                     (__m128i)vsubq_u32(most, vclzq_u32((uint32x4_t)v.high))};
#else
    const __m256i exponent = _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(v)), 23);
    return _mm256_sub_epi32(exponent, _mm256_set1_epi32(127 + least));
#endif
}

#endif
#endif
