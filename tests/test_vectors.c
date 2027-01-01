#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "learned_samples.h"
#include "memory.h"
#include "scan.h"
#include "vectors.h"
#include "weighted_lanes.h"

/*
 * The operations of vectors.h against plain C that says what each of them does. On Intel's processors this checks the
 * plain C, and on ARM what stands for these operations there.
 */
#if TIT_VECTORS

enum {
    ROUNDS = 20000,
    BYTES = 32,
};

typedef union lanes {
    uint8_t u8[32];
    int8_t i8[32];
    uint16_t u16[16];
    int16_t i16[16];
    uint32_t u32[8];
    int32_t i32[8];
    uint64_t u64[4];
    int64_t i64[4];
    float f32[8];
} lanes;

static uint64_t seed = 88172645463325252U;

static uint64_t next(void) {
    seed ^= seed << 13U;
    seed ^= seed >> 7U;
    seed ^= seed << 17U;
    return seed;
}

/* Random bits, or numbers that are small, equal or at the end of what there is. */
static lanes draw(void) {
    static const uint32_t odd[] = {0U, 1U, 0x7FFFU, 0x8000U, 0xFFFFU, 0x7F80FF01U, 0x80008000U, 0xFFFFFFFFU};
    lanes v;
    const uint64_t kind = next() % 4U;
    for (uint32_t i = 0; i < 8U; ++i) {
        const uint32_t bits = (uint32_t)(next() >> 20U);
        v.u32[i] = (kind == 0U) ? bits : (kind == 1U) ? odd[bits % 8U] : (kind == 2U) ? bits & 0x00FF00FFU : bits % 5U;
    }
    return v;
}

TIT_AVX2 static __m256i load(const lanes *v) {
    return _mm256_loadu_si256((const __m256i *)(const void *)v);
}

TIT_AVX2 static void check_same(const char *name, __m256i is, const lanes *should) {
    lanes v;
    _mm256_storeu_si256((__m256i *)(void *)&v, is);
    if (memcmp(&v, should, sizeof v) != 0) {
        fprintf(stderr, "%s\n", name);
    }
    CHECK(memcmp(&v, should, sizeof v) == 0);
}

static int32_t clamp(int64_t v, int32_t least, int32_t most) {
    return (v < least) ? least : (v > most) ? most : (int32_t)v;
}

/* For every lane of a width, what stands in the same lane of a and b gives one of the outcome. */
#define CHECK_LANES(OPERATION, FIELD, EXPRESSION)                                                                      \
    do {                                                                                                               \
        lanes to;                                                                                                      \
        for (uint32_t i = 0; i < BYTES / sizeof to.FIELD[0]; ++i) {                                                    \
            to.FIELD[i] = (__typeof__(to.FIELD[0]))(EXPRESSION);                                                       \
        }                                                                                                              \
        check_same(#OPERATION, OPERATION, &to);                                                                        \
    } while (0)

TIT_AVX2 static void check_sums(const lanes *p, const lanes *q) {
    const lanes a = *p;
    const lanes b = *q;
    const __m256i x = load(p);
    const __m256i y = load(q);
    CHECK_LANES(_mm256_and_si256(x, y), u32, a.u32[i] & b.u32[i]);
    CHECK_LANES(_mm256_or_si256(x, y), u32, a.u32[i] | b.u32[i]);
    CHECK_LANES(_mm256_xor_si256(x, y), u32, a.u32[i] ^ b.u32[i]);
    CHECK_LANES(_mm256_andnot_si256(x, y), u32, ~a.u32[i] & b.u32[i]);
    CHECK_LANES(_mm256_add_epi8(x, y), u8, a.u8[i] + b.u8[i]);
    CHECK_LANES(_mm256_add_epi16(x, y), u16, a.u16[i] + b.u16[i]);
    CHECK_LANES(_mm256_add_epi32(x, y), u32, a.u32[i] + b.u32[i]);
    CHECK_LANES(_mm256_add_epi64(x, y), u64, a.u64[i] + b.u64[i]);
    CHECK_LANES(_mm256_sub_epi16(x, y), u16, a.u16[i] - b.u16[i]);
    CHECK_LANES(_mm256_sub_epi32(x, y), u32, a.u32[i] - b.u32[i]);
    CHECK_LANES(_mm256_adds_epu8(x, y), u8, clamp(a.u8[i] + b.u8[i], 0, UINT8_MAX));
    CHECK_LANES(_mm256_subs_epu16(x, y), u16, clamp(a.u16[i] - b.u16[i], 0, UINT16_MAX));
    CHECK_LANES(_mm256_abs_epi16(x), u16, (a.i16[i] < 0) ? -a.i16[i] : a.i16[i]);
    CHECK_LANES(_mm256_abs_epi32(x), u32, (a.i32[i] < 0) ? 0U - a.u32[i] : a.u32[i]);
    CHECK_LANES(_mm256_max_epu8(x, y), u8, (a.u8[i] > b.u8[i]) ? a.u8[i] : b.u8[i]);
    CHECK_LANES(_mm256_min_epu8(x, y), u8, (a.u8[i] < b.u8[i]) ? a.u8[i] : b.u8[i]);
    CHECK_LANES(_mm256_max_epi16(x, y), i16, (a.i16[i] > b.i16[i]) ? a.i16[i] : b.i16[i]);
    CHECK_LANES(_mm256_min_epi16(x, y), i16, (a.i16[i] < b.i16[i]) ? a.i16[i] : b.i16[i]);
    CHECK_LANES(_mm256_max_epu16(x, y), u16, (a.u16[i] > b.u16[i]) ? a.u16[i] : b.u16[i]);
    CHECK_LANES(_mm256_min_epu16(x, y), u16, (a.u16[i] < b.u16[i]) ? a.u16[i] : b.u16[i]);
    CHECK_LANES(_mm256_max_epi32(x, y), i32, (a.i32[i] > b.i32[i]) ? a.i32[i] : b.i32[i]);
    CHECK_LANES(_mm256_min_epi32(x, y), i32, (a.i32[i] < b.i32[i]) ? a.i32[i] : b.i32[i]);
    CHECK_LANES(_mm256_max_epu32(x, y), u32, (a.u32[i] > b.u32[i]) ? a.u32[i] : b.u32[i]);
    CHECK_LANES(_mm256_min_epu32(x, y), u32, (a.u32[i] < b.u32[i]) ? a.u32[i] : b.u32[i]);
    CHECK_LANES(_mm256_cmpeq_epi8(x, y), u8, (a.u8[i] == b.u8[i]) ? -1 : 0);
    CHECK_LANES(_mm256_cmpeq_epi16(x, y), i16, (a.u16[i] == b.u16[i]) ? -1 : 0);
    CHECK_LANES(_mm256_cmpeq_epi32(x, y), i32, (a.u32[i] == b.u32[i]) ? -1 : 0);
    CHECK_LANES(_mm256_cmpeq_epi64(x, y), i64, (a.u64[i] == b.u64[i]) ? -1 : 0);
    CHECK_LANES(_mm256_cmpgt_epi16(x, y), i16, (a.i16[i] > b.i16[i]) ? -1 : 0);
    CHECK_LANES(_mm256_cmpgt_epi32(x, y), i32, (a.i32[i] > b.i32[i]) ? -1 : 0);
}

/* The sum of two products of 16 bits that stand in a lane of 32. */
static uint32_t add_products(const lanes *a, const lanes *b, uint32_t i) {
    return (uint32_t)(a->i16[2U * i] * b->i16[2U * i]) + (uint32_t)(a->i16[2U * i + 1U] * b->i16[2U * i + 1U]);
}

static int32_t add_small_products(const lanes *a, const lanes *b, uint32_t i) {
    return clamp(a->u8[2U * i] * b->i8[2U * i] + a->u8[2U * i + 1U] * b->i8[2U * i + 1U], INT16_MIN, INT16_MAX);
}

static uint64_t add_distances(const lanes *a, const lanes *b, uint32_t i) {
    uint64_t sum = 0;
    for (uint32_t k = i * 8U; k < i * 8U + 8U; ++k) {
        sum += (uint64_t)((a->u8[k] > b->u8[k]) ? a->u8[k] - b->u8[k] : b->u8[k] - a->u8[k]);
    }
    return sum;
}

TIT_AVX2 static void check_products(const lanes *p, const lanes *q) {
    const lanes a = *p;
    const lanes b = *q;
    const __m256i x = load(p);
    const __m256i y = load(q);
    CHECK_LANES(_mm256_mullo_epi16(x, y), u16, (uint32_t)a.u16[i] * b.u16[i]);
    CHECK_LANES(_mm256_mullo_epi32(x, y), u32, a.u32[i] * b.u32[i]);
    CHECK_LANES(tit_upper_products(x, y), u32, (uint64_t)a.u32[i] * b.u32[i] >> 32U);
    CHECK_LANES(tit_scaled_products(x, y), i32, (int64_t)a.i32[i] * b.i32[i] >> 24U);
    CHECK_LANES(_mm256_madd_epi16(x, y), u32, add_products(&a, &b, i));
    CHECK_LANES(_mm256_maddubs_epi16(x, y), i16, add_small_products(&a, &b, i));
    CHECK_LANES(_mm256_sad_epu8(x, y), u64, add_distances(&a, &b, i));
    const __m256 number = _mm256_cvtepi32_ps(x);
    CHECK_LANES(_mm256_castps_si256(number), f32, (float)a.i32[i]);
    lanes by = b;
    for (uint32_t i = 0; i < 16U; ++i) {
        by.i16[i] = (b.i16[i] == INT16_MIN) ? INT16_MAX : b.i16[i];
    }
    CHECK_LANES(_mm256_mulhrs_epi16(x, load(&by)), i16, (a.i16[i] * by.i16[i] + (1 << 14)) >> 15U);
    for (uint32_t i = 0; i < 8U; ++i) {
        by.u32[i] = 1U + b.u32[i] % TIT_INVERSES;
    }
    CHECK_LANES(tit_invert_lanes(load(&by)), u32, (1U << TIT_INVERSE_BITS) / by.u32[i]);
    for (uint32_t i = 0; i < 8U; ++i) {
        by.u32[i] = 32U + (b.u32[i] & UINT16_MAX);
    }
    CHECK_LANES(tit_logarithms_above(load(&by), 5), u32, 26U - (uint32_t)__builtin_clz(by.u32[i]));
}

TIT_AVX2 static void check_shifts(const lanes *p, const lanes *q) {
    const lanes a = *p;
    lanes by = *q;
    for (uint32_t i = 0; i < 8U; ++i) {
        by.u32[i] %= 32U;
    }
    const __m256i x = load(p);
    const __m256i counts = load(&by);
    lanes wide = {.u64 = {by.u32[0] * 2U, 63U, by.u32[1], 0U}};
    const __m256i wides = load(&wide);
    CHECK_LANES(_mm256_slli_epi16(x, 5), u16, a.u16[i] << 5U);
    CHECK_LANES(_mm256_srli_epi16(x, 3), u16, a.u16[i] >> 3U);
    CHECK_LANES(_mm256_srai_epi16(x, 15), i16, (a.i16[i] < 0) ? -1 : 0);
    CHECK_LANES(_mm256_slli_epi32(x, 7), u32, a.u32[i] << 7U);
    CHECK_LANES(_mm256_srli_epi32(x, 23), u32, a.u32[i] >> 23U);
    CHECK_LANES(_mm256_srai_epi32(x, 4), i32, a.i32[i] >> 4U);
    CHECK_LANES(_mm256_slli_epi64(x, 8), u64, a.u64[i] << 8U);
    CHECK_LANES(_mm256_srli_epi64(x, 24), u64, a.u64[i] >> 24U);
    CHECK_LANES(_mm256_sllv_epi32(x, counts), u32, a.u32[i] << by.u32[i]);
    CHECK_LANES(_mm256_srlv_epi32(x, counts), u32, a.u32[i] >> by.u32[i]);
    CHECK_LANES(_mm256_sllv_epi64(x, wides), u64, a.u64[i] << wide.u64[i]);
    CHECK_LANES(_mm256_srlv_epi64(x, wides), u64, a.u64[i] >> wide.u64[i]);
    CHECK_LANES(_mm256_srl_epi32(x, _mm_cvtsi32_si128(by.i32[0])), u32, a.u32[i] >> by.u32[0]);
    CHECK_LANES(_mm256_sll_epi32(x, _mm_cvtsi32_si128(by.i32[0])), u32, a.u32[i] << by.u32[0]);
    for (uint32_t i = 0; i < 8U; ++i) { /* and where nothing is left */
        by.u32[i] = 32U + by.u32[i];
    }
    CHECK_LANES(_mm256_sllv_epi32(x, load(&by)), u32, 0);
    CHECK_LANES(_mm256_srlv_epi32(x, load(&by)), u32, 0);
    wide = (lanes){.u64 = {64U, 65U, 64U + by.u32[1] % 63U, 127U}};
    CHECK_LANES(_mm256_sllv_epi64(x, load(&wide)), u64, 0);
    CHECK_LANES(_mm256_srlv_epi64(x, load(&wide)), u64, 0);
}

/* Places that count within each half, for lanes of so many bytes. */
#define HALF(SIZE) (16U / (SIZE))
#define BASE(I, SIZE) ((I) / HALF(SIZE) * HALF(SIZE))
#define LOW(FIELD, SIZE) (((i % 2U == 0U) ? a : b).FIELD[BASE(i, SIZE) + i % HALF(SIZE) / 2U])
#define HIGH(FIELD, SIZE) (((i % 2U == 0U) ? a : b).FIELD[BASE(i, SIZE) + i % HALF(SIZE) / 2U + HALF(SIZE) / 2U])
#define PACKED(FIELD, SIZE) /* of numbers that are SIZE bytes long before */                                           \
    (((i / HALF(SIZE) % 2U == 0U) ? a : b).FIELD[i / (2U * HALF(SIZE)) * HALF(SIZE) + i % HALF(SIZE)])

TIT_AVX2 static void check_places(const lanes *p, const lanes *q) {
    const lanes a = *p;
    const lanes b = *q;
    const __m256i x = load(p);
    const __m256i y = load(q);
    CHECK_LANES(_mm256_unpacklo_epi8(x, y), u8, LOW(u8, 1U));
    CHECK_LANES(_mm256_unpackhi_epi8(x, y), u8, HIGH(u8, 1U));
    CHECK_LANES(_mm256_unpacklo_epi16(x, y), u16, LOW(u16, 2U));
    CHECK_LANES(_mm256_unpackhi_epi16(x, y), u16, HIGH(u16, 2U));
    CHECK_LANES(_mm256_unpacklo_epi32(x, y), u32, LOW(u32, 4U));
    CHECK_LANES(_mm256_unpackhi_epi32(x, y), u32, HIGH(u32, 4U));
    CHECK_LANES(_mm256_unpacklo_epi64(x, y), u64, LOW(u64, 8U));
    CHECK_LANES(_mm256_unpackhi_epi64(x, y), u64, HIGH(u64, 8U));
    CHECK_LANES(_mm256_packus_epi16(x, y), u8, clamp(PACKED(i16, 2U), 0, UINT8_MAX));
    CHECK_LANES(_mm256_packs_epi32(x, y), i16, clamp(PACKED(i32, 4U), INT16_MIN, INT16_MAX));
    CHECK_LANES(_mm256_packus_epi32(x, y), u16, clamp(PACKED(i32, 4U), 0, UINT16_MAX));
    CHECK_LANES(_mm256_shuffle_epi8(x, y), u8, (b.u8[i] >= 128U) ? 0 : a.u8[BASE(i, 1U) + b.u8[i] % 16U]);
    CHECK_LANES(_mm256_shuffle_epi32(x, 0x4E), u32, a.u32[i ^ 2U]);
    CHECK_LANES(_mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(x), _mm256_castsi256_ps(y), 0x88)), u32,
                ((i % 4U < 2U) ? a : b).u32[BASE(i, 4U) + i % 2U * 2U]);
    CHECK_LANES(_mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(x), _mm256_castsi256_ps(y), 0xDD)), u32,
                ((i % 4U < 2U) ? a : b).u32[BASE(i, 4U) + i % 2U * 2U + 1U]);
    CHECK_LANES(_mm256_alignr_epi8(x, y, 12), u32, (i % 4U == 0U) ? b.u32[i + 3U] : a.u32[i - 1U]);
    CHECK_LANES(_mm256_permute4x64_epi64(x, 0xD8), u64, a.u64[0xD8U >> (2U * i) & 3U]);
    CHECK_LANES(_mm256_permute4x64_epi64(x, 0x10), u64, a.u64[0x10U >> (2U * i) & 3U]);
    CHECK_LANES(_mm256_permute2x128_si256(x, y, 0x20), u64, ((i < 2U) ? a : b).u64[i % 2U]);
    CHECK_LANES(_mm256_permute2x128_si256(x, y, 0x31), u64, ((i < 2U) ? a : b).u64[i % 2U + 2U]);
    CHECK_LANES(_mm256_permute2x128_si256(x, y, 0x21), u64, (i < 2U) ? a.u64[i + 2U] : b.u64[i - 2U]);
    CHECK_LANES(_mm256_permutevar8x32_epi32(x, y), u32, a.u32[b.u32[i] % 8U]);
    CHECK_LANES(tit_join_words(x, y), u32, (a.u32[i] & UINT16_MAX) | b.u32[i] << 16U);
    CHECK_LANES(_mm256_blend_epi16(x, y, 0xAA), u16, ((i % 2U == 0U) ? a : b).u16[i]);
    CHECK_LANES(_mm256_blend_epi32(x, y, 0xAA), u32, ((i % 2U == 0U) ? a : b).u32[i]);
    CHECK_LANES(_mm256_blend_epi32(x, y, 1), u32, ((i > 0U) ? a : b).u32[i]);
    CHECK_LANES(_mm256_castps_si256(_mm256_blendv_ps(_mm256_castsi256_ps(x), _mm256_castsi256_ps(y),
                                                     _mm256_castsi256_ps(_mm256_slli_epi32(x, 3)))),
                u32, ((a.u32[i] >> 28U & 1U) == 0U) ? a.u32[i] : b.u32[i]);
    CHECK_LANES(_mm256_blendv_epi8(x, y, _mm256_cmpeq_epi8(x, y)), u8, a.u8[i]);
    CHECK_LANES(_mm256_blendv_epi8(x, y, _mm256_cmpgt_epi16(x, y)), i16, (a.i16[i] > b.i16[i]) ? b.i16[i] : a.i16[i]);
}

TIT_AVX2 static void check_halves(const lanes *p, const lanes *q) {
    const lanes a = *p;
    const lanes b = *q;
    const __m256i x = load(p);
    const __m128i half = _mm256_castsi256_si128(x);
    const __m128i other = _mm256_extracti128_si256(x, 1);
    CHECK_LANES(_mm256_inserti128_si256(load(q), half, 1), u64, (i < 2U) ? b.u64[i] : a.u64[i - 2U]);
    CHECK_LANES(_mm256_set_m128i(half, other), u64, a.u64[i ^ 2U]);
    CHECK_LANES(_mm256_broadcastsi128_si256(other), u64, a.u64[i | 2U]);
    CHECK_LANES(_mm256_zextsi128_si256(other), u64, (i < 2U) ? a.u64[i + 2U] : 0U);
    CHECK_LANES(_mm256_cvtepu8_epi16(half), u16, a.u8[i]);
    CHECK_LANES(_mm256_cvtepu8_epi32(half), u32, a.u8[i]);
    CHECK_LANES(_mm256_cvtepu16_epi32(half), u32, a.u16[i]);
    CHECK_LANES(_mm256_cvtepi16_epi32(half), i32, a.i16[i]);
    CHECK_LANES(_mm256_insert_epi16(x, 77, 1), u16, (i == 1U) ? 77U : a.u16[i]);
    CHECK_LANES(_mm256_insert_epi32(x, 77, 1), u32, (i == 1U) ? 77U : a.u32[i]);
    CHECK_LANES(_mm256_set1_epi8(a.i8[0]), i8, a.i8[0]);
    CHECK_LANES(_mm256_set1_epi16(a.i16[0]), i16, a.i16[0]);
    CHECK_LANES(_mm256_set1_epi32(a.i32[0]), i32, a.i32[0]);
    CHECK_LANES(_mm256_set1_epi64x(a.i64[0]), i64, a.i64[0]);
#define TWICE(V) _mm256_broadcastsi128_si256(V)
    CHECK_LANES(TWICE(_mm_shuffle_epi32(half, 0xD8)), u32, a.u32[0xD8U >> (2U * (i % 4U)) & 3U]);
    CHECK_LANES(TWICE(_mm_shuffle_epi32(half, 0xC6)), u32, a.u32[0xC6U >> (2U * (i % 4U)) & 3U]);
    CHECK_LANES(TWICE(_mm_shuffle_epi32(half, 0xB1)), u32, a.u32[i % 4U ^ 1U]);
    CHECK_LANES(TWICE(_mm_alignr_epi8(half, other, 12)), u32, (i % 4U == 0U) ? a.u32[7] : a.u32[i % 4U - 1U]);
    CHECK_LANES(TWICE(_mm_slli_si128(half, 4)), u32, (i % 4U == 0U) ? 0U : a.u32[i % 4U - 1U]);
    CHECK_LANES(TWICE(_mm_insert_epi16(half, 99, 3)), u16, (i % 8U == 3U) ? 99U : a.u16[i % 8U]);
    CHECK_LANES(TWICE(_mm_packs_epi16(half, other)), i8, clamp(a.i16[i % 16U], INT8_MIN, INT8_MAX));
    CHECK_LANES(TWICE(_mm_loadl_epi64((const __m128i *)(const void *)p)), u64, (i % 2U == 0U) ? a.u64[0] : 0U);
    CHECK_LANES(TWICE(_mm_castpd_si128(_mm_loadh_pd(_mm_load_sd((const double *)(const void *)&p->u64[1]),
                                                    (const double *)(const void *)&p->u64[3]))),
                u64, a.u64[i % 2U * 2U + 1U]);
#undef TWICE
    CHECK(_mm_extract_epi32(half, 2) == a.i32[2] && _mm_cvtsi128_si32(other) == a.i32[4]);
    CHECK(_mm_cvtsi128_si64(other) == a.i64[2] && _mm256_cvtsi256_si32(x) == a.i32[0]);
}

/* The number of 32 bits that begins at any byte. */
static uint32_t look_up(const void *table, size_t place) {
    uint32_t v;
    memcpy(&v, (const uint8_t *)table + place, sizeof v);
    return v;
}

/* What leaves a vector, and what is looked up by its numbers. */
TIT_AVX2 static void check_masks(const lanes *p, const lanes *q) {
    const lanes a = *p;
    const __m256i x = load(p);
    uint32_t bytes = 0;
    uint32_t numbers = 0;
    uint32_t pairs = 0;
    bool is_apart = true;
    bool is_empty = true;
    for (uint32_t i = 0; i < BYTES; ++i) {
        bytes |= (uint32_t)(p->u8[i] >> 7U) << i;
        is_empty = is_empty && p->u8[i] == 0U;
        is_apart = is_apart && (p->u8[i] & q->u8[i]) == 0U;
    }
    for (uint32_t i = 0; i < 8U; ++i) {
        numbers |= (p->u32[i] >> 31U) << i;
        pairs |= (uint32_t)(p->u64[i / 2U] >> 63U) << i / 2U;
    }
    CHECK((uint32_t)_mm256_movemask_epi8(x) == bytes);
    CHECK((uint32_t)_mm_movemask_epi8(_mm256_extracti128_si256(x, 1)) == bytes >> 16U);
    CHECK((uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(x)) == numbers);
    CHECK((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(x)) == pairs);
    CHECK((_mm256_testz_si256(x, load(q)) != 0) == is_apart);
    CHECK((_mm256_testz_si256(x, x) != 0) == is_empty);
    const uint32_t kept = a.u8[1] % 64U; /* bits, below others that do not count */
    CHECK(_bzhi_u32(a.u32[1], (q->u32[0] & ~0xFFU) | kept) ==
          ((kept < 32U) ? a.u32[1] & ((1U << kept) - 1U) : a.u32[1]));
    CHECK(_lzcnt_u64(a.u64[2]) == ((a.u64[2] == 0U) ? 64U : (uint64_t)__builtin_clzll(a.u64[2])));

    union {
        uint64_t u64[64];
        uint32_t u32[128];
    } table;
    lanes places = a;
    for (uint32_t i = 0; i < 64U; ++i) {
        table.u64[i] = next();
    }
    for (uint32_t i = 0; i < 8U; ++i) {
        places.u32[i] %= 64U;
    }
    const __m256i at = load(&places);
    CHECK_LANES(_mm256_i32gather_epi32((const int *)(const void *)&table, at, 4), u32, table.u32[places.u32[i]]);
    CHECK_LANES(_mm256_i32gather_epi32((const int *)(const void *)&table, at, 8), u64,
                (table.u64[places.u32[2U * i]] & UINT32_MAX) | table.u64[places.u32[2U * i + 1U]] << 32U);
    CHECK_LANES(_mm256_i32gather_epi64((const long long *)(const void *)&table, _mm256_castsi256_si128(at), 8), u64,
                table.u64[places.u32[i]]);
    const int *from = (const int *)(const void *)&table;
    CHECK_LANES(_mm256_i32gather_epi32(from, at, 1), u32, look_up(&table, places.u32[i]));
    CHECK_LANES(_mm256_i32gather_epi32(from, at, 2), u32, look_up(&table, 2U * (size_t)places.u32[i]));
    const __m128i half = _mm256_castsi256_si128(at);
    CHECK_LANES(_mm256_broadcastsi128_si256(_mm_i32gather_epi32(from, half, 2)), u32,
                look_up(&table, 2U * (size_t)places.u32[i % 4U]));
    CHECK_LANES(_mm256_broadcastsi128_si256(_mm_i32gather_epi32(from, half, 4)), u32, table.u32[places.u32[i % 4U]]);
}

/* Rows of pixels of both sizes, as they come from a caller: at any address, and with nothing behind the last one. */
static void check_scan(void) {
    enum { MOST = 200, ROWS = 2 };
    const uint32_t width = 1U + (uint32_t)(next() % MOST);
    const uint32_t bytes = 3U + (uint32_t)(next() % 2U);
    const size_t stride = (size_t)width * bytes;
    uint8_t *pixels = malloc(ROWS * stride);
    CHECK(pixels != NULL);
    const uint64_t calm = 1U + next() % 40U;
    for (size_t i = 0; i < ROWS * stride; ++i) {
        const uint8_t same = (i >= bytes) ? pixels[i - ((i >= stride && next() % 8U != 0U) ? stride : bytes)] : 0U;
        pixels[i] = (next() % calm == 0U) ? (uint8_t)(next() % 3U) : same;
    }
    const tit_view view = {.pixels = pixels,
                           .stride = stride,
                           .width = width,
                           .height = ROWS,
                           .bytes = bytes,
                           .ignored = (bytes == 3U || next() % 2U == 0U) ? 0xFF000000U : 0U};
    uint64_t left[2][MOST / 64 + 1];
    uint64_t up[2][MOST / 64 + 1];
    uint64_t above[MOST / 64 + 1];
    for (uint32_t y = 0; y < ROWS; ++y) {
        tit_scan_row(&view, y, (y > 0U) ? above : NULL, left[0], up[0]);
        tit_scan_row_plain(&view, y, left[1], up[1]);
        CHECK(memcmp(left[0], left[1], tit_row_words(width) * sizeof left[0][0]) == 0);
        CHECK(memcmp(up[0], up[1], tit_row_words(width) * sizeof up[0][0]) == 0);
        memcpy(above, left[0], sizeof above);
    }
    free(pixels);
}

/* A value near the one before, or any that samples may have. */
static int16_t draw_value(int16_t before) {
    const int32_t most = TIT_LEARNED_LARGEST >> (uint32_t)(next() % 14U);
    const uint64_t place = next() % (2U * (uint32_t)most + 1U);
    return (next() % 8U == 0U) ? (int16_t)((int32_t)place - most) : before;
}

/* The records that trees are learned from, whatever cuts there are and wherever numbers change their class. */
static void check_records(uint32_t count) {
    tit_learned_samples s[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        CHECK(tit_learned_open(&s[i], count, count, (1U << TIT_LEARNED_PROPERTIES) - 5U, i == 0U));
    }
    int16_t value = 0;
    for (size_t i = 0; i < (size_t)s->stride * (TIT_LEARNED_PROPERTIES - 1U); ++i) {
        value = draw_value(value);
        s[0].values[i] = s[1].values[i] = value;
    }
    for (size_t i = 0; i < (size_t)s->stride * TIT_LEARNED_PREDICTORS; ++i) {
        const uint64_t near = (UINT64_C(1) << next() % 16U) + next() % 3U - 1U;
        s[0].numbers[i] = s[1].numbers[i] = (uint16_t)near;
    }
    for (uint32_t i = 0; i < 2U; ++i) {
        CHECK(tit_learned_cut(&s[i]));
    }
    for (uint32_t i = 0; i < count; ++i) {
        const tit_learned_record *a = &s[0].records[i];
        const tit_learned_record *b = &s[1].records[i];
        CHECK(a->number == b->number && memcmp(a->classes, b->classes, sizeof a->classes) == 0);
        for (uint32_t p = 0; p < TIT_LEARNED_PROPERTIES; ++p) {
            CHECK((s->properties >> p & 1U) == 0U || a->steps[p] == b->steps[p]);
        }
    }
    tit_learned_close(&s[0]);
    tit_learned_close(&s[1]);
}

int main(void) {
    for (uint32_t count = 1; count < 70000U; count += 1U + count / 7U) {
        check_records((count < TIT_LEARNED_MOST) ? count : TIT_LEARNED_MOST);
    }
    for (uint32_t i = 0; tit_cpu_has_vectors() && i < ROUNDS; ++i) {
        const lanes a = draw();
        const lanes b = (next() % 4U == 0U) ? a : draw();
        check_sums(&a, &b);
        check_products(&a, &b);
        check_shifts(&a, &b);
        check_places(&a, &b);
        check_halves(&a, &b);
        check_masks(&a, &b);
        check_scan();
    }
    return 0;
}

#else
int main(void) {
    return 0;
}
#endif
