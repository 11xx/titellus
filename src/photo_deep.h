#ifndef TIT_PHOTO_DEEP_H
#define TIT_PHOTO_DEEP_H

#include "deep.h"
#include "frame.h"

/*
 * Photographs of any depth, coloured or grey: each sample is written as its difference from the weighted guess, in a
 * context that tells how far such guesses were off nearby.
 */
typedef struct tit_deep_photo {
    tit_frame frame; /* without its sections; this chooses the size of groups */
    const tit_deep *deep;
    const uint32_t *cells; /* row by row, or null for the picture itself */
} tit_deep_photo;

/* Adds the frame. False when memory runs out. */
bool tit_add_deep_photo(tit_file *file, tit_pool *pool, const tit_deep_photo *photo);

#endif
