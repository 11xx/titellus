#ifndef TIT_PIECES_H
#define TIT_PIECES_H

#include "colours.h"
#include "match.h"

/*
 * The colours in the pieces of one kind. They are read in chunks, side by side, and each chunk numbers the colours in
 * its own way until all have been read.
 */

/* How often a colour comes in a span. */
typedef struct tit_tally {
    uint32_t number; /* counted over all chunks */
    uint32_t uses;
} tit_tally;

/* Some rows of a piece. */
typedef struct tit_span {
    uint32_t piece;
    uint32_t y; /* within the piece */
    uint32_t rows;
    uint32_t tally_count;
    size_t pixels; /* where its pixels begin among all */
    size_t tallies;
    uint64_t changes; /* in sixteenths of a bit, about what it takes when pixels are written as changes */
    uint64_t places; /* and at least, unless its colours come elsewhere too, when they are places in a palette */
} tit_span;

typedef struct tit_chunk {
    uint32_t first; /* of its spans */
    uint32_t end;
    size_t pixels; /* where its pixels begin, and so its tallies too */
    size_t pixel_count;
    tit_colours colours;
    uint32_t *numbers; /* of its colours, counted over all chunks */
} tit_chunk;

typedef struct tit_pieces {
    const tit_words *words;
    const tit_matches *matches;
    tit_colours colours; /* number 0 is no difference to the ground */
    uint32_t *pixels; /* the chunk's number of each pixel's colour */
    tit_tally *tallies;
    tit_span *spans;
    uint32_t span_count;
    tit_chunk *chunks;
    uint32_t chunk_count;
} tit_pieces;

/*
 * Reads the pieces that are letters. Those that are clearly photographs are made such, and their colours left out.
 * False when memory runs out; free it all the same.
 */
bool tit_read_pieces(tit_pieces *p, tit_pool *pool, const tit_words *words, tit_matches *matches);
void tit_free_pieces(tit_pieces *p);

/* The cells of a row of a piece. Those of the row above lie as far before them as the word is wide. */
static inline const uint32_t *tit_piece_cells(const tit_words *words, const tit_piece *p, uint32_t y) {
    const tit_word *w = &words->words[p->word];
    return words->cells + w->cells + (size_t)(p->y + y) * w->width + p->x;
}

#endif
