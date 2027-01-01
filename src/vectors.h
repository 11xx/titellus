#ifndef TIT_VECTORS_H
#define TIT_VECTORS_H

#include "cpu.h"

/*
 * Vector code is written once, with the names that Intel gave its operations. For ARM this file says what they mean
 * there: a register of 256 bits is two of 128. Only the operations and the constants that are in use are there.
 */
#if TIT_X86
#include <immintrin.h>

/* The lower halves of numbers of 32 bits: those of low stay where they are, and those of high go above them. */
TIT_AVX2 static inline __m256i tit_join_words(__m256i low, __m256i high) {
    return _mm256_blend_epi16(low, _mm256_slli_epi32(high, 16), 0xAA);
}

/* The upper halves of products of numbers without sign. */
TIT_AVX2 static inline __m256i tit_upper_products(__m256i a, __m256i b) {
    const __m256i even = _mm256_srli_epi64(_mm256_mul_epu32(a, b), 32);
    const __m256i odd = _mm256_mul_epu32(_mm256_srli_epi64(a, 32), _mm256_srli_epi64(b, 32));
    return _mm256_blend_epi32(even, odd, 0xAA);
}

/* Products of numbers with a sign, divided by 1 << 24. */
TIT_AVX2 static inline __m256i tit_scaled_products(__m256i a, __m256i b) {
    const __m256i even = _mm256_mul_epi32(a, b);
    const __m256i odd = _mm256_mul_epi32(_mm256_srli_epi64(a, 32), _mm256_srli_epi64(b, 32));
    return _mm256_blend_epi32(_mm256_srli_epi64(even, 24), _mm256_slli_epi64(odd, 8), 0xAA);
}

#elif TIT_ARM
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

typedef uint8x16_t __m128i;
typedef struct __m256i {
    __m128i low, high;
} __m256i;
typedef __m128i __m128;
typedef __m128i __m128d;
typedef __m256i __m256;
typedef __m256i __m256d;

#define TIT_OF_ONE(NAME, EXPRESSION)                                                                                   \
    static inline __m128i _mm_##NAME(__m128i a) {                                                                      \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_##NAME(__m256i a) {                                                                   \
        return (__m256i){_mm_##NAME(a.low), _mm_##NAME(a.high)};                                                       \
    }
#define TIT_OF_TWO(NAME, WIDE, EXPRESSION)                                                                             \
    static inline __m128i _mm_##NAME(__m128i a, __m128i b) {                                                           \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_##WIDE(__m256i a, __m256i b) {                                                        \
        return (__m256i){_mm_##NAME(a.low, b.low), _mm_##NAME(a.high, b.high)};                                        \
    }
#define TIT_SHIFT(NAME, EXPRESSION)                                                                                    \
    static inline __m128i _mm_##NAME(__m128i a, int n) {                                                               \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_##NAME(__m256i a, int n) {                                                            \
        return (__m256i){_mm_##NAME(a.low, n), _mm_##NAME(a.high, n)};                                                 \
    }
#define TIT_SAME(NAME, KIND, EXPRESSION)                                                                               \
    static inline __m128i _mm_set1_##NAME(KIND v) {                                                                    \
        return (__m128i)(EXPRESSION);                                                                                  \
    }                                                                                                                  \
    static inline __m256i _mm256_set1_##NAME(KIND v) {                                                                 \
        return (__m256i){_mm_set1_##NAME(v), _mm_set1_##NAME(v)};                                                      \
    }

TIT_SAME(epi8, int, vdupq_n_s8((int8_t)v))
TIT_SAME(epi16, int, vdupq_n_s16((int16_t)v))
TIT_SAME(epi32, int, vdupq_n_s32(v))
TIT_SAME(epi64x, int64_t, vdupq_n_s64(v))
TIT_SAME(ps, float, vdupq_n_f32(v))

TIT_OF_ONE(abs_epi16, vabsq_s16((int16x8_t)a))
TIT_OF_ONE(abs_epi32, vabsq_s32((int32x4_t)a))
TIT_OF_ONE(cvtepi32_ps, vcvtq_f32_s32((int32x4_t)a))

TIT_OF_TWO(and_si128, and_si256, a &b)
TIT_OF_TWO(andnot_si128, andnot_si256, vbicq_u8(b, a))
TIT_OF_TWO(or_si128, or_si256, a | b)
TIT_OF_TWO(xor_si128, xor_si256, a ^ b)
TIT_OF_TWO(add_epi8, add_epi8, a + b)
TIT_OF_TWO(add_epi16, add_epi16, (uint16x8_t)a + (uint16x8_t)b)
TIT_OF_TWO(add_epi32, add_epi32, (uint32x4_t)a + (uint32x4_t)b)
TIT_OF_TWO(add_epi64, add_epi64, (uint64x2_t)a + (uint64x2_t)b)
TIT_OF_TWO(sub_epi16, sub_epi16, (uint16x8_t)a - (uint16x8_t)b)
TIT_OF_TWO(sub_epi32, sub_epi32, (uint32x4_t)a - (uint32x4_t)b)
TIT_OF_TWO(adds_epu8, adds_epu8, vqaddq_u8(a, b))
TIT_OF_TWO(subs_epu16, subs_epu16, vqsubq_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(max_epu8, max_epu8, vmaxq_u8(a, b))
TIT_OF_TWO(min_epu8, min_epu8, vminq_u8(a, b))
TIT_OF_TWO(max_epi16, max_epi16, vmaxq_s16((int16x8_t)a, (int16x8_t)b))
TIT_OF_TWO(min_epi16, min_epi16, vminq_s16((int16x8_t)a, (int16x8_t)b))
TIT_OF_TWO(max_epu16, max_epu16, vmaxq_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(min_epu16, min_epu16, vminq_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(max_epi32, max_epi32, vmaxq_s32((int32x4_t)a, (int32x4_t)b))
TIT_OF_TWO(min_epi32, min_epi32, vminq_s32((int32x4_t)a, (int32x4_t)b))
TIT_OF_TWO(max_epu32, max_epu32, vmaxq_u32((uint32x4_t)a, (uint32x4_t)b))
TIT_OF_TWO(min_epu32, min_epu32, vminq_u32((uint32x4_t)a, (uint32x4_t)b))
TIT_OF_TWO(cmpeq_epi8, cmpeq_epi8, vceqq_u8(a, b))
TIT_OF_TWO(cmpeq_epi16, cmpeq_epi16, vceqq_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(cmpeq_epi32, cmpeq_epi32, vceqq_u32((uint32x4_t)a, (uint32x4_t)b))
TIT_OF_TWO(cmpeq_epi64, cmpeq_epi64, vceqq_u64((uint64x2_t)a, (uint64x2_t)b))
TIT_OF_TWO(cmpgt_epi16, cmpgt_epi16, vcgtq_s16((int16x8_t)a, (int16x8_t)b))
TIT_OF_TWO(cmpgt_epi32, cmpgt_epi32, vcgtq_s32((int32x4_t)a, (int32x4_t)b))
TIT_OF_TWO(sad_epu8, sad_epu8, vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(vabdq_u8(a, b)))))

TIT_OF_TWO(mullo_epi16, mullo_epi16, (uint16x8_t)a *(uint16x8_t)b)
TIT_OF_TWO(mullo_epi32, mullo_epi32, (uint32x4_t)a *(uint32x4_t)b)
/* The same but for the product of two least numbers, which AVX2 lets wrap around. */
TIT_OF_TWO(mulhrs_epi16, mulhrs_epi16, vqrdmulhq_s16((int16x8_t)a, (int16x8_t)b))
TIT_OF_TWO(maddubs_epi16, maddubs_epi16,
           vqaddq_s16((int16x8_t)(a & (__m128i)vdupq_n_u16(255)) * ((int16x8_t)((uint16x8_t)b << 8) >> 8),
                      (int16x8_t)((uint16x8_t)a >> 8) * ((int16x8_t)b >> 8)))
TIT_OF_TWO(madd_epi16, madd_epi16,
           vpaddq_s32(vmull_s16(vget_low_s16((int16x8_t)a), vget_low_s16((int16x8_t)b)),
                      vmull_high_s16((int16x8_t)a, (int16x8_t)b)))

/* A place from 128 on gives 0, and any other one counts by its last four bits. */
TIT_OF_TWO(shuffle_epi8, shuffle_epi8, vqtbl1q_u8(a, b &vdupq_n_u8(0x8F)))
TIT_OF_TWO(packs_epi16, packs_epi16, vqmovn_high_s16(vqmovn_s16((int16x8_t)a), (int16x8_t)b))
TIT_OF_TWO(packus_epi16, packus_epi16, vqmovun_high_s16(vqmovun_s16((int16x8_t)a), (int16x8_t)b))
TIT_OF_TWO(packs_epi32, packs_epi32, vqmovn_high_s32(vqmovn_s32((int32x4_t)a), (int32x4_t)b))
TIT_OF_TWO(packus_epi32, packus_epi32, vqmovun_high_s32(vqmovun_s32((int32x4_t)a), (int32x4_t)b))
TIT_OF_TWO(unpacklo_epi8, unpacklo_epi8, vzip1q_u8(a, b))
TIT_OF_TWO(unpackhi_epi8, unpackhi_epi8, vzip2q_u8(a, b))
TIT_OF_TWO(unpacklo_epi16, unpacklo_epi16, vzip1q_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(unpackhi_epi16, unpackhi_epi16, vzip2q_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(unpacklo_epi32, unpacklo_epi32, vzip1q_u32((uint32x4_t)a, (uint32x4_t)b))
TIT_OF_TWO(unpackhi_epi32, unpackhi_epi32, vzip2q_u32((uint32x4_t)a, (uint32x4_t)b))
TIT_OF_TWO(unpacklo_epi64, unpacklo_epi64, vzip1q_u64((uint64x2_t)a, (uint64x2_t)b))
TIT_OF_TWO(unpackhi_epi64, unpackhi_epi64, vzip2q_u64((uint64x2_t)a, (uint64x2_t)b))

/* By as many bits as the compiler knows, and by a count for each number, where one from 128 on gives anything. */
TIT_SHIFT(slli_epi16, (uint16x8_t)a << n)
TIT_SHIFT(srli_epi16, (uint16x8_t)a >> n)
TIT_SHIFT(srai_epi16, (int16x8_t)a >> n)
TIT_SHIFT(slli_epi32, (uint32x4_t)a << n)
TIT_SHIFT(srli_epi32, (uint32x4_t)a >> n)
TIT_SHIFT(srai_epi32, (int32x4_t)a >> n)
TIT_SHIFT(slli_epi64, (uint64x2_t)a << n)
TIT_SHIFT(srli_epi64, (uint64x2_t)a >> n)
TIT_OF_TWO(sllv_epi32, sllv_epi32, vshlq_u32((uint32x4_t)a, (int32x4_t)b))
TIT_OF_TWO(srlv_epi32, srlv_epi32, vshlq_u32((uint32x4_t)a, vnegq_s32((int32x4_t)b)))
TIT_OF_TWO(sllv_epi64, sllv_epi64, vshlq_u64((uint64x2_t)a, (int64x2_t)b))
TIT_OF_TWO(srlv_epi64, srlv_epi64, vshlq_u64((uint64x2_t)a, vnegq_s64((int64x2_t)b)))

/* Places and bytes that have to be constants, which only macros pass on. */
#define _mm_slli_si128(A, N) vextq_u8(vdupq_n_u8(0), (A), 16 - (N))
#define _mm_alignr_epi8(A, B, N) vextq_u8((B), (A), (N))
#define _mm_insert_epi16(A, V, N) ((__m128i)vsetq_lane_u16((uint16_t)(V), (uint16x8_t)(A), (N)))
#define _mm_extract_epi32(A, N) vgetq_lane_s32((int32x4_t)(A), (N))
#define _mm256_insert_epi16(A, V, N) ((__m256i){_mm_insert_epi16((A).low, (V), (N)), (A).high}) /* below 8 */
#define _mm256_insert_epi32(A, V, N)                                                                                   \
    ((__m256i){(__m128i)vsetq_lane_s32((V), (int32x4_t)(A).low, (N)), (A).high}) /* below 4 */
#define _mm_setr_epi8(...) ((__m128i)(int8x16_t){__VA_ARGS__})
#define _mm_setr_epi32(...) ((__m128i)(int32x4_t){__VA_ARGS__})
#define _mm256_setr_epi8(...) tit_bytes_of((const int8_t[32]){__VA_ARGS__})
#define _mm256_setr_epi32(...) tit_bytes_of((const int32_t[8]){__VA_ARGS__})
#define _MM_SHUFFLE(D, C, B, A) ((D) << 6 | (C) << 4 | (B) << 2 | (A))

static inline __m256i tit_bytes_of(const void *p) {
    return (__m256i){vld1q_u8(p), vld1q_u8((const uint8_t *)p + 16)};
}

static inline __m256i _mm256_alignr_epi8(__m256i a, __m256i b, int n) {
    (void)n; /* 12, all that is in use */
    return (__m256i){_mm_alignr_epi8(a.low, b.low, 12), _mm_alignr_epi8(a.high, b.high, 12)};
}

/* Any four numbers. Where n is a constant, compilers find the operations for them. */
static inline __m128i _mm_shuffle_epi32(__m128i a, int n) {
    const uint32x4_t v = (uint32x4_t)a;
    switch (n) {
    case _MM_SHUFFLE(1, 0, 3, 2):
        return (__m128i)vextq_u32(v, v, 2);
    case _MM_SHUFFLE(2, 3, 0, 1):
        return (__m128i)vrev64q_u32(v);
    default:
        return (__m128i)(uint32x4_t){v[n & 3], v[n >> 2 & 3], v[n >> 4 & 3], v[n >> 6 & 3]};
    }
}

static inline __m256i _mm256_shuffle_epi32(__m256i a, int n) {
    return (__m256i){_mm_shuffle_epi32(a.low, n), _mm_shuffle_epi32(a.high, n)};
}

/* For even numbers, and for odd ones. */
static inline __m256i _mm256_shuffle_ps(__m256i a, __m256i b, int n) {
    const uint32x4_t v[4] = {(uint32x4_t)a.low, (uint32x4_t)b.low, (uint32x4_t)a.high, (uint32x4_t)b.high};
    return (n == 0x88) ? (__m256i){(__m128i)vuzp1q_u32(v[0], v[1]), (__m128i)vuzp1q_u32(v[2], v[3])}
                       : (__m256i){(__m128i)vuzp2q_u32(v[0], v[1]), (__m128i)vuzp2q_u32(v[2], v[3])};
}

/* For the odd numbers of b, and for its first one. */
static inline __m256i _mm256_blend_epi16(__m256i a, __m256i b, int n) {
    (void)n;
    const uint8x16_t odd = (uint8x16_t)vdupq_n_u32(0xFFFF0000U);
    return (__m256i){vbslq_u8(odd, b.low, a.low), vbslq_u8(odd, b.high, a.high)};
}

static inline __m256i _mm256_blend_epi32(__m256i a, __m256i b, int n) {
    if (n == 1) {
        return (__m256i){(__m128i)vcopyq_laneq_u32((uint32x4_t)a.low, 0, (uint32x4_t)b.low, 0), a.high};
    }
    const uint8x16_t odd = (uint8x16_t)vdupq_n_u64(0xFFFFFFFF00000000U);
    return (__m256i){vbslq_u8(odd, b.low, a.low), vbslq_u8(odd, b.high, a.high)};
}

/* Every byte of the mask has to be 0x00 or 0xFF, where Intel only asks for its highest bit. */
static inline __m256i _mm256_blendv_epi8(__m256i a, __m256i b, __m256i mask) {
    return (__m256i){vbslq_u8(mask.low, b.low, a.low), vbslq_u8(mask.high, b.high, a.high)};
}

/* Here the highest bit of each number counts. */
static inline __m256i _mm256_blendv_ps(__m256i a, __m256i b, __m256i mask) {
    return _mm256_blendv_epi8(a, b, _mm256_srai_epi32(mask, 31));
}

/* The highest bit of each byte. */
static inline int _mm256_movemask_epi8(__m256i a) {
    const uint8x16_t bit = (uint8x16_t)vdupq_n_u64(0x8040201008040201U);
    const uint8x16_t low = (uint8x16_t)((int8x16_t)a.low >> 7) & bit;
    const uint8x16_t high = (uint8x16_t)((int8x16_t)a.high >> 7) & bit;
    const uint8x16_t pairs = vpaddq_u8(low, high);
    const uint8x16_t fours = vpaddq_u8(pairs, pairs);
    return vgetq_lane_s32((int32x4_t)vpaddq_u8(fours, fours), 0);
}

static inline int _mm_movemask_epi8(__m128i a) {
    return _mm256_movemask_epi8((__m256i){a, vdupq_n_u8(0)});
}

/* The highest bit of each number. */
static inline int _mm256_movemask_ps(__m256i a) {
    const uint16x8_t signs = vshrq_n_u16(vuzp2q_u16((uint16x8_t)a.low, (uint16x8_t)a.high), 15);
    return vaddvq_u16(vshlq_u16(signs, (int16x8_t){0, 1, 2, 3, 4, 5, 6, 7}));
}

static inline int _mm256_movemask_pd(__m256i a) {
    const uint32x4_t signs = vshrq_n_u32(vuzp2q_u32((uint32x4_t)a.low, (uint32x4_t)a.high), 31);
    return (int)vaddvq_u32(vshlq_u32(signs, (int32x4_t){0, 1, 2, 3}));
}

/* Whether no bit is set in both. */
static inline int _mm_testz_si128(__m128i a, __m128i b) {
    const uint32x4_t both = (uint32x4_t)(a & b);
    return vgetq_lane_u64((uint64x2_t)vpmaxq_u32(both, both), 0) == 0U;
}

static inline int _mm256_testz_si256(__m256i a, __m256i b) {
    const uint32x4_t both = vpmaxq_u32((uint32x4_t)(a.low & b.low), (uint32x4_t)(a.high & b.high));
    return vgetq_lane_u64((uint64x2_t)vpmaxq_u32(both, both), 0) == 0U;
}

static inline __m128i _mm_setzero_si128(void) {
    return vdupq_n_u8(0);
}

static inline __m128i _mm_cvtsi32_si128(int v) {
    return (__m128i)vsetq_lane_s32(v, vdupq_n_s32(0), 0);
}

static inline int _mm_cvtsi128_si32(__m128i a) {
    return vgetq_lane_s32((int32x4_t)a, 0);
}

static inline long long _mm_cvtsi128_si64(__m128i a) {
    return vgetq_lane_s64((int64x2_t)a, 0);
}

static inline __m128i _mm_loadu_si128(const __m128i *p) {
    return vld1q_u8((const uint8_t *)p);
}

static inline void _mm_storeu_si128(__m128i *p, __m128i a) {
    vst1q_u8((uint8_t *)p, a);
}

static inline __m128i _mm_loadl_epi64(const __m128i *p) {
    return vcombine_u8(vld1_u8((const uint8_t *)p), vdup_n_u8(0));
}

static inline void _mm_storel_epi64(__m128i *p, __m128i a) {
    vst1_u8((uint8_t *)p, vget_low_u8(a));
}

static inline __m128d _mm_load_sd(const double *p) {
    return vcombine_u8(vld1_u8((const uint8_t *)p), vdup_n_u8(0));
}

static inline __m128d _mm_loadh_pd(__m128d a, const double *p) {
    return vcombine_u8(vget_low_u8(a), vld1_u8((const uint8_t *)p));
}

static inline __m256i _mm256_loadu_si256(const __m256i *p) {
    return tit_bytes_of(p);
}

static inline void _mm256_storeu_si256(__m256i *p, __m256i a) {
    vst1q_u8((uint8_t *)p, a.low);
    vst1q_u8((uint8_t *)p + 16, a.high);
}
#define _mm256_store_si256 _mm256_storeu_si256

static inline __m256i _mm256_setzero_si256(void) {
    return (__m256i){vdupq_n_u8(0), vdupq_n_u8(0)};
}

/* Between halves and wholes. What is not said about the upper half may be anything. */
#define _mm_castps_si128(A) (A)
#define _mm_castpd_si128(A) (A)
#define _mm256_castsi256_ps(A) (A)
#define _mm256_castsi256_pd(A) (A)
#define _mm256_castps_si256(A) (A)
#define _mm256_castsi256_si128(A) ((A).low)
#define _mm256_castsi128_si256 _mm256_broadcastsi128_si256
#define _mm256_cvtsi256_si32(A) _mm_cvtsi128_si32((A).low)

static inline __m256i _mm256_broadcastsi128_si256(__m128i a) {
    return (__m256i){a, a};
}

static inline __m256i _mm256_zextsi128_si256(__m128i a) {
    return (__m256i){a, vdupq_n_u8(0)};
}

static inline __m256i _mm256_set_m128i(__m128i high, __m128i low) {
    return (__m256i){low, high};
}

static inline __m128i _mm256_extracti128_si256(__m256i a, int n) {
    return (n == 0) ? a.low : a.high;
}

static inline __m256i _mm256_inserti128_si256(__m256i a, __m128i b, int n) {
    return (n == 0) ? (__m256i){b, a.high} : (__m256i){a.low, b};
}

static inline __m256i _mm256_cvtepu8_epi16(__m128i a) {
    return (__m256i){(__m128i)vmovl_u8(vget_low_u8(a)), (__m128i)vmovl_high_u8(a)};
}

static inline __m256i _mm256_cvtepu8_epi32(__m128i a) {
    const uint16x8_t wide = vmovl_u8(vget_low_u8(a));
    return (__m256i){(__m128i)vmovl_u16(vget_low_u16(wide)), (__m128i)vmovl_high_u16(wide)};
}

static inline __m256i _mm256_cvtepu16_epi32(__m128i a) {
    return (__m256i){(__m128i)vmovl_u16(vget_low_u16((uint16x8_t)a)), (__m128i)vmovl_high_u16((uint16x8_t)a)};
}

static inline __m256i _mm256_cvtepi16_epi32(__m128i a) {
    return (__m256i){(__m128i)vmovl_s16(vget_low_s16((int16x8_t)a)), (__m128i)vmovl_high_s16((int16x8_t)a)};
}

static inline __m256i _mm256_permute2x128_si256(__m256i a, __m256i b, int n) {
    const __m256i low = (n & 2) != 0 ? b : a;
    const __m256i high = (n & 32) != 0 ? b : a;
    return (__m256i){(n & 1) != 0 ? low.high : low.low, (n & 16) != 0 ? high.high : high.low};
}

static inline uint64x1_t tit_part(__m256i a, int n) {
    const uint64x2_t half = (uint64x2_t)((n & 2) != 0 ? a.high : a.low);
    return (n & 1) != 0 ? vget_high_u64(half) : vget_low_u64(half);
}

static inline __m256i _mm256_permute4x64_epi64(__m256i a, int n) {
    return (__m256i){(__m128i)vcombine_u64(tit_part(a, n), tit_part(a, n >> 2)),
                     (__m128i)vcombine_u64(tit_part(a, n >> 4), tit_part(a, n >> 6))};
}

/* Picks any of eight numbers for each place. */
static inline __m256i _mm256_permutevar8x32_epi32(__m256i a, __m256i places) {
    const uint8x16x2_t from = {{a.low, a.high}};
    const uint32x4_t step = vdupq_n_u32(0x04040404);
    const uint32x4_t first = vdupq_n_u32(0x03020100);
    const uint32x4_t low = ((uint32x4_t)places.low & 7U) * step + first;
    const uint32x4_t high = ((uint32x4_t)places.high & 7U) * step + first;
    return (__m256i){vqtbl2q_u8(from, (__m128i)low), vqtbl2q_u8(from, (__m128i)high)};
}

/* All numbers by the same count, below 32. */
static inline __m128i _mm_srl_epi32(__m128i a, __m128i by) {
    return (__m128i)vshlq_u32((uint32x4_t)a, vnegq_s32(vdupq_laneq_s32((int32x4_t)by, 0)));
}

static inline __m256i _mm256_srl_epi32(__m256i a, __m128i by) {
    return (__m256i){_mm_srl_epi32(a.low, by), _mm_srl_epi32(a.high, by)};
}

static inline __m256i _mm256_sll_epi32(__m256i a, __m128i by) {
    const int32x4_t count = vdupq_laneq_s32((int32x4_t)by, 0);
    return (__m256i){(__m128i)vshlq_u32((uint32x4_t)a.low, count), (__m128i)vshlq_u32((uint32x4_t)a.high, count)};
}

/* A number at any address. */
typedef uint32_t tit_loose __attribute__((aligned(1), may_alias));

/* Looks into a table of 32 bits, whose places count so many bytes. Two places leave a vector at once. */
static inline uint32x4_t tit_gather(const void *table, __m128i places, size_t size) {
    const uint8_t *from = table;
    const uint64_t low = vgetq_lane_u64((uint64x2_t)places, 0);
    const uint64_t high = vgetq_lane_u64((uint64x2_t)places, 1);
    uint32x4_t v = vdupq_n_u32(*(const tit_loose *)(from + (uint32_t)low * size));
    v = vsetq_lane_u32(*(const tit_loose *)(from + (low >> 32U) * size), v, 1);
    v = vsetq_lane_u32(*(const tit_loose *)(from + (uint32_t)high * size), v, 2);
    return vsetq_lane_u32(*(const tit_loose *)(from + (high >> 32U) * size), v, 3);
}

static inline __m128i _mm_i32gather_epi32(const int *table, __m128i places, size_t size) {
    return (__m128i)tit_gather(table, places, size);
}

static inline __m256i _mm256_i32gather_epi32(const int *table, __m256i places, size_t size) {
    return (__m256i){(__m128i)tit_gather(table, places.low, size), (__m128i)tit_gather(table, places.high, size)};
}

static inline __m256i _mm256_i32gather_epi64(const long long *table, __m128i places, size_t size) {
    uint64x2_t v[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        const uint64_t both =
            vgetq_lane_u64((i == 0U) ? (uint64x2_t)places : vextq_u64((uint64x2_t)places, (uint64x2_t)places, 1), 0);
        const uint8_t *from = (const uint8_t *)table;
        v[i] = vcombine_u64((uint64x1_t)vld1_u8(from + (uint32_t)both * size),
                            (uint64x1_t)vld1_u8(from + (both >> 32U) * size));
    }
    return (__m256i){(__m128i)v[0], (__m128i)v[1]};
}

/* These three do what those of the same names do above. */
TIT_OF_TWO(join_words, join_words, vtrn1q_u16((uint16x8_t)a, (uint16x8_t)b))
TIT_OF_TWO(upper_products, upper_products,
           vuzp2q_u32((uint32x4_t)vmull_u32(vget_low_u32((uint32x4_t)a), vget_low_u32((uint32x4_t)b)),
                      (uint32x4_t)vmull_high_u32((uint32x4_t)a, (uint32x4_t)b)))
TIT_OF_TWO(scaled_products, scaled_products,
           vshrn_high_n_s64(vshrn_n_s64(vmull_s32(vget_low_s32((int32x4_t)a), vget_low_s32((int32x4_t)b)), 24),
                            vmull_high_s32((int32x4_t)a, (int32x4_t)b), 24))
#define tit_join_words _mm256_join_words
#define tit_upper_products _mm256_upper_products
#define tit_scaled_products _mm256_scaled_products

/* As the instruction does, this takes the count from the lowest byte, which has to be below 64. */
static inline uint32_t _bzhi_u32(uint32_t v, uint32_t count) {
    return v & (uint32_t)((UINT64_C(1) << (count % 64U)) - 1U);
}

static inline uint64_t _lzcnt_u64(uint64_t v) {
    return (v == 0U) ? 64U : (uint64_t)__builtin_clzll(v);
}

#endif

#endif
