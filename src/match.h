#ifndef TIT_MATCH_H
#define TIT_MATCH_H

#include "words.h"

/*
 * Finds what the words of a picture have in common. What comes for the first time is a piece, a box that goes to the
 * sheet of letters. Every taken word is then put together from places, boxes cut out of pieces.
 */
enum {
    TIT_MAX_PIECE_WIDTH = 256,
};

typedef enum tit_sheet_kind {
    TIT_LETTERS, /* few colours, written as places in a palette */
    TIT_MAPS, /* regions with few colours for their size, written alike */
    TIT_PHOTOS,
    TIT_SHEETS,
} tit_sheet_kind;

typedef struct tit_piece {
    uint32_t word;
    uint32_t x; /* within the word */
    uint32_t y;
    uint32_t width;
    uint32_t height;
    tit_sheet_kind sheet;
    uint32_t pixel_class; /* of letters, those with much the same colours */
} tit_piece;

/* A box within a piece, however often it is used. */
typedef struct tit_cut {
    uint32_t piece;
    uint32_t x; /* within the piece */
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t uses;
} tit_cut;

typedef struct tit_place {
    uint32_t cut;
    uint32_t x; /* in the picture */
    uint32_t y;
} tit_place;

typedef struct tit_matches {
    tit_piece *pieces;
    size_t piece_capacity;
    uint32_t piece_count;
    tit_cut *cuts;
    size_t cut_capacity;
    uint32_t cut_count;
    tit_place *places;
    size_t place_capacity;
    uint32_t place_count;
    uint64_t map_area; /* of the regions on that sheet, and of what is even between them */
} tit_matches;

typedef struct tit_matcher tit_matcher;

/* Finds all pieces, but no cuts or places yet. Null when memory runs out. */
tit_matcher *tit_find_pieces(tit_matches *found, tit_pool *pool, const tit_words *words, const tit_regions *regions,
                             const tit_grid *grid);

/*
 * Puts the words together. Meanwhile others may read the pieces, and change their sheets and classes. False when memory
 * runs out.
 */
bool tit_place_words(tit_matcher *m, tit_pool *pool);

/* Null is allowed. The matches stay. */
void tit_free_matcher(tit_matcher *m);
void tit_free_matches(tit_matches *found);

#endif
