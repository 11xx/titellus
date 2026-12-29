#ifndef TIT_WORDS_H
#define TIT_WORDS_H

#include "cells.h"
#include "pool.h"
#include "rows.h"

/*
 * Marks that hang together are a word: a few letters, an icon. A word is cut at its blank columns into glyphs. What it
 * holds are cells, one for each pixel of its box: how much the pixel differs from the ground, 0 where it does not.
 */
typedef struct tit_word {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t ink; /* cells that may differ from 0; not counted for tiles */
    uint32_t base; /* the ground behind its marks */
    bool is_mixed; /* they do not all have the same; also set where that is not known */
    bool taken; /* false when its marks stay in the ground layer */
    uint32_t region; /* one more than the number of the region that it is, which has neither columns nor glyphs, or 0 */
    uint32_t tiles; /* the first of the words that this one is cut into, or 0; its cells are theirs */
    size_t cells; /* where its cells begin, row by row; a region has none */
    uint32_t columns; /* where its columns begin */
} tit_word;

/* What is needed to tell columns apart without looking at their cells. */
typedef struct tit_column {
    uint64_t hash; /* of its cells from the first one that is not 0 to the last */
    uint16_t top;
    uint16_t end; /* below its last cell, 0 for a blank column */
    uint32_t ink;
} tit_column;

enum { TIT_CELLS_BEHIND = 8 }; /* that may be read behind the last one of all words */

typedef struct tit_glyph {
    uint64_t hash;
    uint32_t word;
    uint32_t x; /* within the word */
    uint32_t width;
    uint32_t top;
    uint32_t height;
    uint32_t ink;
} tit_glyph;

typedef struct tit_words {
    tit_word *words;
    uint32_t count;
    uint32_t *cells; /* with TIT_CELLS_BEHIND behind the last word's */
    const tit_view *view; /* which tells the order of the channels in the cells */
    tit_column *columns;
    tit_glyph *glyphs; /* word by word, from left to right */
    size_t glyph_count;
    bool is_tangled; /* the boxes of words cover each other so much that they take too much memory; no more was done */
} tit_words;

/*
 * Finds the words of all bands, which follow each other, and numbers their marks. False when memory runs out. A large
 * word that is full of marks is a drawing and better seen as a region: when there are any and drawings is not null, it
 * gets their boxes and nothing else is done.
 */
bool tit_find_words(tit_words *found, tit_pool *pool, tit_band *bands, uint32_t band_count, const tit_view *view,
                    const tit_maps *maps, tit_regions *drawings);
void tit_free_words(tit_words *found);

/*
 * Fills the columns of words from their cells and appends their glyphs, of which the list has capacity for so many.
 * For words from the first to before the end that are taken and neither regions nor tiled.
 */
bool tit_index_words(tit_words *words, uint32_t first, uint32_t end, size_t *glyph_capacity);

#endif
