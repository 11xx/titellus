#ifndef TIT_RECUT_H
#define TIT_RECUT_H

#include "match.h"
#include "patches.h"

/*
 * A single tall piece makes a sheet as high as itself, and all that is empty beside it is written and read as well.
 * Pieces of a kind are cut into parts of at most some rows, and with them the cuts and places that go beyond one part.
 * The first part keeps the number of the piece; the others stand behind all pieces.
 */

/* How many places more there are when the pieces of a kind are cut every so many rows. */
uint64_t tit_recut_places(const tit_matches *m, tit_sheet_kind kind, uint32_t rows);

/* Gives new lists with the parts, and keeps the old ones. Pieces of other kinds are the same in both. */
bool tit_recut(tit_matches *parts, const tit_matches *m, tit_sheet_kind kind, uint32_t rows);

#endif
