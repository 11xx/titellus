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

#if TIT_X86

#include <immintrin.h>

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

TIT_AVX2 static inline uint64_t same_bytes(const uint8_t *a, const uint8_t *b) {
    const __m256i low = _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)a),
                                          _mm256_loadu_si256((const __m256i *)(const void *)b));
    const __m256i high = _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(a + 32)),
                                           _mm256_loadu_si256((const __m256i *)(const void *)(b + 32)));
    return (uint32_t)_mm256_movemask_epi8(low) | (uint64_t)(uint32_t)_mm256_movemask_epi8(high) << 32U;
}

/* 64 pixels of three bytes. */
TIT_AVX2 static inline uint64_t same_threes(const uint8_t *a, const uint8_t *b) {
    const uint64_t x = same_bytes(a, b);
    const uint64_t y = same_bytes(a + 64, b + 64);
    const uint64_t z = same_bytes(a + 128, b + 128);
    return ((x & y & z) == ~UINT64_C(0)) ? ~UINT64_C(0) : join_thirds(x, y, z);
}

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

TIT_AVX2 static void scan_row_avx2(const tit_view *v, uint32_t y, uint64_t *like_left, uint64_t *like_up) {
    const uint8_t *row = v->pixels + y * v->stride;
    const uint8_t *above = (y > 0U) ? row - v->stride : row;
    const size_t bytes = v->bytes;
    const size_t whole = v->width / 64U;
    const __m256i ignored = _mm256_set1_epi32((int32_t)v->ignored);
    for (size_t i = 0; i < whole; ++i) {
        const uint8_t *here = row + i * 64U * bytes;
        const uint8_t *up = above + i * 64U * bytes;
        uint8_t first[64 * 4 + 32];
        const uint8_t *left = first;
        if (i > 0U) {
            left = here - bytes;
        } else { /* where nothing is to the left */
            memcpy(first, here, bytes);
            memcpy(first + bytes, here, 63U * bytes);
        }
        like_left[i] = (bytes == 3U) ? same_threes(here, left) : same_fours(here, left, ignored);
        like_up[i] = (bytes == 3U) ? same_threes(here, up) : same_fours(here, up, ignored);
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

void tit_scan_row(const tit_view *v, uint32_t y, uint64_t *like_left, uint64_t *like_up) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        scan_row_avx2(v, y, like_left, like_up);
        return;
    }
#endif
    tit_scan_row_plain(v, y, like_left, like_up);
}
