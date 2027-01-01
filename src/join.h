#ifndef TIT_JOIN_H
#define TIT_JOIN_H

#include "match.h"
#include "patches.h"

/*
 * Letters that follow each other on the page more than once, or that are used nowhere else, stand side by side on their
 * sheet too, so that one patch shows them together. Pieces that are joined are a row: they keep the distances that they
 * have on the page, none is above or below another, and they get their place on the sheet as one box.
 */
typedef struct tit_joined {
    const tit_matches *matches;
    /* As in the matches. The box of a cut may be larger than its piece; above it, y is counted modulo 1 << 32. */
    tit_cut *cuts;
    uint32_t cut_count;
    tit_place *places;
    uint32_t place_count;
    uint32_t *heads; /* for each piece, the first one of its row, which may be itself */
    tit_spot *offsets; /* of each piece in the box of its row */
    tit_spot *sizes; /* of the box, for each head */
} tit_joined;

/*
 * Joins the letters once their classes are known; cuts that nothing uses any more stay in the list. False when memory
 * runs out; free it all the same.
 */
bool tit_join_letters(tit_joined *joined, const tit_matches *matches);
void tit_free_joined(tit_joined *joined);

#endif
