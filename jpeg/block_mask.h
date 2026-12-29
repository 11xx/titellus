#ifndef TIJ_BLOCK_MASK_H
#define TIJ_BLOCK_MASK_H

#include <stdint.h>

#include "cpu.h"

#if TIT_X86
#include <emmintrin.h>
#endif

/* A bit for each coefficient of a block that is not zero, the first one lowest. */
static inline uint64_t tij_block_mask(const int16_t *block) {
#if TIT_X86
    uint64_t mask = 0;
    const __m128i zero = _mm_setzero_si128();
    for (uint32_t i = 0; i < 4U; ++i) {
        const __m128i low = _mm_loadu_si128((const __m128i *)(const void *)(block + (size_t)i * 16U));
        const __m128i high = _mm_loadu_si128((const __m128i *)(const void *)(block + (size_t)i * 16U + 8U));
        const __m128i is_zero = _mm_packs_epi16(_mm_cmpeq_epi16(low, zero), _mm_cmpeq_epi16(high, zero));
        mask |= (uint64_t)((uint32_t)_mm_movemask_epi8(is_zero) & 0xFFFFU) << 16U * i;
    }
    return ~mask;
#else
    uint64_t mask = 0;
    for (uint32_t i = 0; i < 64U; ++i) {
        mask |= (uint64_t)(block[i] != 0) << i;
    }
    return mask;
#endif
}

#endif
