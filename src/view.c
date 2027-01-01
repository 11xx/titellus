#include "view.h"

#include <string.h>

#include "cpu.h"

static uint32_t swap(uint32_t pixel) {
    return (pixel & 0xFF00FF00U) | (pixel & 0xFFU) << 16U | (pixel >> 16U & 0xFFU);
}

static void load_plainly(const tit_view *v, uint32_t x, uint32_t y, uint32_t count, uint32_t *restrict to) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t pixel = tit_view_pixel(v, x + i, y);
        to[i] = v->is_swapped ? swap(pixel) : pixel;
    }
}

#if TIT_VECTORS

#include "vectors.h"

/* Loads eight pixels at a time as long as that many bytes can be read, and returns how many. */
TIT_AVX2 static uint32_t load_avx2(const tit_view *v, uint32_t x, uint32_t y, uint32_t count, uint32_t *restrict to) {
    const uint8_t *from = v->pixels + y * v->stride + (size_t)x * v->bytes;
    const __m256i ignored = _mm256_set1_epi32((int32_t)v->ignored);
    const __m128i order = v->is_swapped ? _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15)
                                        : _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m128i threes = v->is_swapped ? _mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1)
                                         : _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    const __m256i shuffle = _mm256_broadcastsi128_si256((v->bytes == 3U) ? threes : order);
    const size_t half = (size_t)v->bytes * 4U;
    uint32_t i = 0;
    for (; i + 10U <= count; i += 8U, from += half * 2U) { /* the load of three bytes a pixel reads beyond the eighth */
        const __m256i low = _mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)from));
        const __m256i both =
            _mm256_inserti128_si256(low, _mm_loadu_si128((const __m128i *)(const void *)(from + half)), 1);
        _mm256_storeu_si256((__m256i *)(void *)(to + i), _mm256_or_si256(_mm256_shuffle_epi8(both, shuffle), ignored));
    }
    return i;
}

#endif

void tit_load_pixels(const tit_view *v, uint32_t x, uint32_t y, uint32_t count, uint32_t *restrict to) {
    uint32_t done = 0;
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
        done = load_avx2(v, x, y, count, to);
    }
#endif
    load_plainly(v, x + done, y, count - done, to + done);
}
