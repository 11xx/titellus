#ifndef TIT_LEAF_INDEX_H
#define TIT_LEAF_INDEX_H

#include "leaf_parts.h"

/*
 * Which pieces of a leaf hold the same few columns as a glyph. A slice has to be compared with these alone, and not
 * with all letters that came before it.
 */

/* Adds the pieces that came since the last time. False when memory runs out. */
bool tit_index_pieces(tit_leaf *leaf);

/*
 * Puts a piece on the list for this slice unless it is there. The list has room for all pieces that are in the index.
 */
void tit_list_piece(tit_leaf *leaf, uint32_t piece, uint32_t *pieces, uint32_t *count);

/* Does so with some pieces that share columns with a glyph. */
void tit_find_alike(tit_leaf *leaf, const tit_column *columns, uint32_t width, uint32_t *pieces, uint32_t *count);

/* Begins the list of another slice, and forgets all pieces for another leaf. */
void tit_start_list(tit_leaf *leaf);
void tit_forget_index(tit_leaf *leaf);
void tit_free_index(tit_leaf *leaf);

#endif
