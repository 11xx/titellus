#ifndef TIT_LETTERS_H
#define TIT_LETTERS_H

#include "indexed.h"

/*
 * A frame of pixels that are places in a palette of few colours, as the edges of letters have them. Rows whose letters
 * are written in different colours can belong to different classes.
 */
typedef struct tit_letters {
    tit_frame frame;
    const uint16_t *places; /* of all pixels, row by row */
    const int32_t *palette; /* first channel first */
    uint32_t colours;
    const uint32_t *starts; /* the place of the ground's colour for each class */
    const tit_stretch *stretches;
    uint32_t classes;
} tit_letters;

/* Adds the frame. Where the numbers written for a stretch of pixels came before, they are copied. */
bool tit_add_letters(tit_file *file, tit_pool *pool, const tit_letters *letters);

#endif
