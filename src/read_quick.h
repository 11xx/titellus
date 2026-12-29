#ifndef TIT_READ_QUICK_H
#define TIT_READ_QUICK_H

#include "read_modular.h"

/*
 * A quick way for planes whose tree asks only for the row, the samples to the left and above, and slopes with at most
 * two limits each, and whose leaves predict simply: this library writes the numbers of palettes so. What a sample is
 * predicted by and coded with comes out of one table then, instead of a walk through the tree. The palettes of large
 * drawings, which are single rows whose tree asks only for the column, are read from leaf to leaf.
 */

/* Packs the codes so that a number takes two looks. Does nothing for codes that the quick way cannot read. */
titellus_status tit_quick_pack(tit_guard *guard, tit_coding *coding);

/* Reads a plane with the tree that is left for it. done stays false, and nothing is read, if the tree asks for more. */
titellus_status tit_quick_read(tit_guard *guard, tit_in *in, const tit_plane *plane, const tit_coding *coding,
                               const tit_read_tree *tree, tit_symbols *symbols, const tit_row_sink *sink, bool *done);

#endif
