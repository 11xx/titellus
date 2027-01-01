#ifndef TIT_READ_TINTS_H
#define TIT_READ_TINTS_H

#include "read_modular.h"

/* What stands in the places of a pixel of 3 or 4 bytes. */
typedef struct tit_tint_kind {
    int32_t planes[4]; /* TIT_NO_ALPHA stands for a place without a plane */
    bool is_ink; /* samples of 16 bits are kept in two halves, or else they are limited to what 8 bits show */
} tit_tint_kind;

/* The colours of a palette as pixels in the order of the caller's bytes, and a last one of zeros. */
typedef struct tit_tints {
    uint32_t *low; /* or null; freeing it frees the other, too */
    uint32_t *high; /* the upper halves of ink, or null when all of them are 0 */
} tit_tints;

/*
 * These give no tints when memory runs out, or when a sample of ink needs more than 16 bits. The first one takes the
 * rows of a plane, the second one numbers that lie as far from each other as there are lanes, and the third one some
 * of the tints that there are already.
 */
tit_tints tit_tints_mix(tit_guard *guard, const tit_plane *palette, const tit_tint_kind *kind);
tit_tints tit_tints_mix_lane(tit_guard *guard, const int16_t *palette, size_t row, uint32_t count,
                             const tit_tint_kind *kind);
tit_tints tit_tints_pick(tit_guard *guard, const tit_tints *from, const int32_t *places, uint32_t count);
void tit_tints_close(tit_guard *guard, tit_tints *tints);

#endif
