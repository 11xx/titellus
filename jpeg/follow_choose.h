#ifndef TIJ_FOLLOW_CHOOSE_H
#define TIJ_FOLLOW_CHOOSE_H

#include "ac_write.h"

/* How much of luma is taken away from the two channels of chroma, for each tile of a frame. */
typedef struct tij_factors {
    int8_t *of[TIJ_CHANNELS]; /* null for luma, and for all when nothing follows */
    uint32_t columns; /* of tiles */
    uint32_t rows;
} tij_factors;

/*
 * Finds the factors that leave the least in chroma, and takes away what follows from luma. Only pictures whose
 * channels all have the same size can have factors. False when memory runs out.
 */
bool tij_factors_choose(tit_pool *pool, const tij_channels *channels, tij_component *const components[TIJ_CHANNELS],
                        tij_factors *factors);

#endif
