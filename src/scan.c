#include "scan.h"

#include <string.h>

#include "cpu.h"

/* Bits behind the last pixel of a row, which count as like their neighbours. */
static uint64_t beyond(uint32_t width) {
    return (width % 64U == 0U) ? 0U : ~UINT64_C(0) << (width % 64U);
}

void tit_scan_row_plain(const tit_view *v, uint32_t y, uint64_t *like_left, uint64_t *like_up) {
    const size_t words = tit_row_words(v->width);
    uint32_t left = 0;
    for (size_t i = 0; i < words; ++i) {
        const uint32_t from = (uint32_t)i * 64U;
        const uint32_t count = (v->width - from < 64U) ? v->width - from : 64U;
        uint64_t lefts = 0;
        uint64_t ups = 0;
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t here = tit_view_pixel(v, from + k, y);
            lefts |= (uint64_t)(from + k > 0U && here == left) << k;
            ups |= (uint64_t)(y > 0U && here == tit_view_pixel(v, from + k, y - 1U)) << k;
            left = here;
        }
        like_left[i] = lefts;
        like_up[i] = ups;
    }
    like_left[words - 1U] |= beyond(v->width);
    like_up[words - 1U] |= (y > 0U) ? beyond(v->width) : 0U;
}

#if TIT_VECTORS

#include "vectors.h"

#if TIT_X86
/* One bit for each three, set where all three are. The words hold 192 bits of 64 pixels. */
TIT_AVX2 static inline uint64_t join_thirds(uint64_t a, uint64_t b, uint64_t c) {
    const uint64_t first = UINT64_C(0x9249249249249249);
    const uint64_t second = UINT64_C(0x4924924924924924);
    const uint64_t third = UINT64_C(0x2492492492492492);
    const uint64_t x = a & (a >> 1U | b << 63U) & (a >> 2U | b << 62U);
    const uint64_t y = b & (b >> 1U | c << 63U) & (b >> 2U | c << 62U);
    const uint64_t z = c & c >> 1U & c >> 2U;
    return _pext_u64(x, first) | _pext_u64(y, second) << 22U | _pext_u64(z, third) << 43U;
}

TIT_AVX2 static inline __m256i equal_bytes(const uint8_t *a, const uint8_t *b) {
    return _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)a),
                             _mm256_loadu_si256((const __m256i *)(const void *)b));
}

TIT_AVX2 static inline uint64_t join_masks(__m256i low, __m256i high) {
    return (uint32_t)_mm256_movemask_epi8(low) | (uint64_t)(uint32_t)_mm256_movemask_epi8(high) << 32U;
}

/* 64 pixels of three bytes. */
TIT_AVX2 static inline uint64_t same_threes(const uint8_t *a, const uint8_t *b) {
    const __m256i x0 = equal_bytes(a, b);
    const __m256i x1 = equal_bytes(a + 32, b + 32);
    const __m256i x2 = equal_bytes(a + 64, b + 64);
    const __m256i x3 = equal_bytes(a + 96, b + 96);
    const __m256i x4 = equal_bytes(a + 128, b + 128);
    const __m256i x5 = equal_bytes(a + 160, b + 160);
    const __m256i all = _mm256_and_si256(_mm256_and_si256(_mm256_and_si256(x0, x1), _mm256_and_si256(x2, x3)),
                                         _mm256_and_si256(x4, x5));
    if (_mm256_movemask_epi8(all) == -1) {
        return ~UINT64_C(0);
    }
    return join_thirds(join_masks(x0, x1), join_masks(x2, x3), join_masks(x4, x5));
}

#define like_threes_before same_threes

/* 64 pixels of four bytes, less the bits that have no meaning. */
TIT_AVX2 static inline uint64_t same_fours(const uint8_t *a, const uint8_t *b, __m256i ignored) {
    uint64_t same = 0;
    for (uint32_t i = 0; i < 8U; ++i) {
        const __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(a + (size_t)i * 32U));
        const __m256i y = _mm256_loadu_si256((const __m256i *)(const void *)(b + (size_t)i * 32U));
        const __m256i equal = _mm256_cmpeq_epi32(_mm256_or_si256(x, ignored), _mm256_or_si256(y, ignored));
        same |= (uint64_t)(uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(equal)) << (i * 8U);
    }
    return same;
}

#else

/* A bit for each byte of 64, which is 0x00 or 0xFF. */
static inline uint64_t join_bytes(const uint8x16_t v[4]) {
    const uint8x16_t bit = (uint8x16_t)vdupq_n_u64(0x8040201008040201U);
    const uint8x16_t low = vpaddq_u8(v[0] & bit, v[1] & bit);
    const uint8x16_t high = vpaddq_u8(v[2] & bit, v[3] & bit);
    const uint8x16_t fours = vpaddq_u8(low, high);
    return vgetq_lane_u64((uint64x2_t)vpaddq_u8(fours, fours), 0);
}

static inline uint8x16_t same_planes(uint8x16x3_t a, uint8x16x3_t b) {
    return vceqzq_u8((a.val[0] ^ b.val[0]) | (a.val[1] ^ b.val[1]) | (a.val[2] ^ b.val[2]));
}

/* 64 pixels of three bytes. */
static inline uint64_t same_threes(const uint8_t *a, const uint8_t *b) {
    uint8x16_t unlike = vdupq_n_u8(0);
    for (size_t i = 0; i < 192U; i += 32U) {
        unlike |= (vld1q_u8(a + i) ^ vld1q_u8(b + i)) | (vld1q_u8(a + i + 16U) ^ vld1q_u8(b + i + 16U));
    }
    if (_mm_testz_si128(unlike, unlike) != 0) {
        return ~UINT64_C(0);
    }
    uint8x16_t same[4];
    for (size_t i = 0; i < 4U; ++i) {
        same[i] = same_planes(vld3q_u8(a + i * 48U), vld3q_u8(b + i * 48U));
    }
    return join_bytes(same);
}

/* The same against what stands one pixel before each, where b leads to that of the first one. */
static inline uint64_t like_threes_before(const uint8_t *a, const uint8_t *b) {
    uint8x16x3_t last = vld3q_dup_u8(b);
    uint8x16_t same[4];
    for (size_t i = 0; i < 4U; ++i) {
        const uint8x16x3_t here = vld3q_u8(a + i * 48U);
        uint8x16x3_t before;
        for (size_t k = 0; k < 3U; ++k) {
            before.val[k] = vextq_u8(last.val[k], here.val[k], 15);
        }
        same[i] = same_planes(here, before);
        last = here;
    }
    return join_bytes(same);
}

/* 64 pixels of four bytes, less the bits that have no meaning. */
static inline uint64_t same_fours(const uint8_t *a, const uint8_t *b, __m256i ignored) {
    uint8x16_t unlike[4];
    for (size_t i = 0; i < 4U; ++i) {
        uint16x8_t halves[2];
        for (size_t k = 0; k < 2U; ++k) {
            const uint8_t *x = a + i * 64U + k * 32U;
            const uint8_t *y = b + i * 64U + k * 32U;
            const uint32x4_t low = (uint32x4_t)vbicq_u8(vld1q_u8(x) ^ vld1q_u8(y), ignored.low);
            const uint32x4_t high = (uint32x4_t)vbicq_u8(vld1q_u8(x + 16U) ^ vld1q_u8(y + 16U), ignored.low);
            halves[k] = vuzp1q_u16((uint16x8_t)vtstq_u32(low, low), (uint16x8_t)vtstq_u32(high, high));
        }
        unlike[i] = vuzp1q_u8((uint8x16_t)halves[0], (uint8x16_t)halves[1]);
    }
    return ~join_bytes(unlike);
}
#endif

TIT_AVX2 static void scan_row_avx2(const tit_view *v, uint32_t y, const uint64_t *left_above, uint64_t *like_left,
                                   uint64_t *like_up) {
    const uint8_t *row = v->pixels + y * v->stride;
    const uint8_t *above = (y > 0U) ? row - v->stride : row;
    const size_t bytes = v->bytes;
    const size_t whole = v->width / 64U;
    const __m256i ignored = _mm256_set1_epi32((int32_t)v->ignored);
    for (size_t i = 0; i < whole; ++i) {
        const uint8_t *here = row + i * 64U * bytes;
        const uint8_t *up = above + i * 64U * bytes;
        like_up[i] = (bytes == 3U) ? same_threes(here, up) : same_fours(here, up, ignored);
        /* The pixel to the left of the first one has to be the same as well. */
        if (left_above != NULL && like_up[i] == ~UINT64_C(0) && (i == 0U || like_up[i - 1U] >> 63U != 0U)) {
            like_left[i] = left_above[i];
            continue;
        }
        uint8_t first[64 * 4 + 32];
        const uint8_t *left = first;
        if (i > 0U) {
            left = here - bytes;
        } else { /* where nothing is to the left */
            memcpy(first, here, bytes);
            memcpy(first + bytes, here, 63U * bytes);
        }
        like_left[i] = (bytes == 3U) ? like_threes_before(here, left) : same_fours(here, left, ignored);
    }
    const uint32_t from = (uint32_t)whole * 64U;
    if (from < v->width) {
        uint64_t lefts = beyond(v->width);
        uint64_t ups = lefts;
        for (uint32_t x = from; x < v->width; ++x) {
            const uint32_t here = tit_view_pixel(v, x, y);
            lefts |= (uint64_t)(x > 0U && here == tit_view_pixel(v, x - 1U, y)) << (x - from);
            ups |= (uint64_t)(y > 0U && here == tit_view_pixel(v, x, y - 1U)) << (x - from);
        }
        like_left[whole] = lefts;
        like_up[whole] = ups;
    }
    like_left[0] &= ~UINT64_C(1);
    if (y == 0U) {
        memset(like_up, 0, tit_row_words(v->width) * sizeof *like_up);
    }
}

#endif

void tit_scan_row(const tit_view *v, uint32_t y, const uint64_t *left_above, uint64_t *like_left, uint64_t *like_up) {
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        scan_row_avx2(v, y, left_above, like_left, like_up);
        return;
    }
#endif
    (void)left_above;
    tit_scan_row_plain(v, y, like_left, like_up);
}
