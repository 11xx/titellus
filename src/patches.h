#ifndef TIT_PATCHES_H
#define TIT_PATCHES_H

#include "entropy.h"
#include "pool.h"

/*
 * The dictionary at the beginning of a frame that says which boxes of earlier sheets are put where. Colours are added
 * to what the frame itself holds; alpha is left as it is.
 */
typedef struct tit_spot {
    uint32_t x;
    uint32_t y;
} tit_spot;

typedef struct tit_patch {
    uint32_t slot; /* of the sheet */
    uint32_t x; /* in the sheet */
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t first; /* of its spots, which are sorted by row and then by column */
    uint32_t count; /* at least 1 */
} tit_patch;

/* Starts the section with the dictionary. */
bool tit_put_patches(tit_bits *out, tit_pool *pool, const tit_patch *patches, uint32_t count, const tit_spot *spots,
                     bool has_alpha);

#endif
