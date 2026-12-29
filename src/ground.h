#ifndef TIT_GROUND_H
#define TIT_GROUND_H

#include "scan.h"

/*
 * The ground of a screen is what lies behind its letters and pictures: large even areas and long lines. It spreads
 * from blocks that a run fills, over neighbours of the same colour: once down and once up, so that not all pixels that
 * are connected with it in a roundabout way are found.
 */
enum {
    TIT_GROUND_BLOCK = 32, /* pixels like the one before them, from a multiple of this on, make a run be noticed */
    TIT_GROUND_REACH = 24, /* rows beyond a band that are looked at to connect its pixels */
};

/* The maps of all rows, words for each. */
typedef struct tit_maps {
    size_t words;
    uint32_t height;
    uint64_t *like_left;
    uint64_t *like_up;
    uint64_t *ground;
} tit_maps;

/* Fills the ground of the rows from first to before last; the other maps are complete. The lines are lent. */
void tit_find_ground(const tit_maps *maps, uint32_t first, uint32_t last, uint64_t *scratch);

/*
 * Whether a picture is made of rules and little else, as an empty table is: its rows are of very few kinds, none
 * changes often, and lines go down through most of them or none. Words cut from it would cost more than its steps. This
 * does not hold for marks that stand apart, as on dotted paper. Needs the maps of likeness.
 */
bool tit_is_ruled(const tit_maps *maps, uint32_t width);

/* The words of scratch memory for a band of this many rows. */
size_t tit_ground_scratch(const tit_maps *maps, uint32_t rows);

#endif
