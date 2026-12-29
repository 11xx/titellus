#ifndef TIT_STRIPS_H
#define TIT_STRIPS_H

#include "grid.h"
#include "match.h"

/*
 * What the cells of a grid become. One that comes for the first time goes to the sheet, side by side with those new
 * ones that follow it. Any stretch of such a strip can then be put in many places at once.
 */

/* Adds the strips to words that have been found, as words without glyphs. False when memory runs out. */
bool tit_add_strips(tit_grid *g, tit_words *words);

/* Adds the places of all cells. The strips are the pieces from the first one on. False when memory runs out. */
bool tit_place_strips(const tit_grid *g, uint32_t first_piece, tit_matches *found);

#endif
