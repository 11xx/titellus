#ifndef TIJ_FOLLOW_H
#define TIJ_FOLLOW_H

#include "vardct.h"

/*
 * Chroma that follows luma: a factor for each tile says how much of each coefficient of luma is expected in chroma.
 * ratios holds, for each coefficient, the quantum of luma divided by that of chroma, with TIJ_FACTOR_BITS of fraction.
 */
static inline int32_t tij_follow_scale(int32_t factor) {
    return factor * (1 << TIJ_FACTOR_BITS) / TIJ_FACTOR_UNITS;
}

/* A ratio times such a scale, rounded. */
static inline int64_t tij_follow_step(int32_t ratio, int32_t scale) {
    return ((int64_t)ratio * scale + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
}

/* What a coefficient of luma makes expect in chroma. */
static inline int64_t tij_follow_guess(int32_t luma, int64_t step) {
    return (luma * step + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
}

/* The ratios of two tables of quantisation. */
static inline void tij_follow_ratios(const uint16_t *luma, const uint16_t *chroma, int32_t ratios[TIJ_COEFFICIENTS]) {
    for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
        ratios[i] = (int32_t)(((uint32_t)luma[i] << TIJ_FACTOR_BITS) / chroma[i]);
    }
}

#endif
