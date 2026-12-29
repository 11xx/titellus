#ifndef TIT_COLUMNS_H
#define TIT_COLUMNS_H

#include "words.h"

/* The columns of words, told apart by sums over their cells. */
enum {
    TIT_MAX_WORD_HEIGHT = 400,
    TIT_BOX_STEP = 8, /* pixels that tit_read_box takes at once; narrower words need room for as many cells more */
};

/* Hashes only hint at what is alike. A test build keeps next to nothing of them, so that they are often wrong. */
#ifdef TIT_WEAK_HASHES
#define TIT_KEPT_BITS UINT64_C(3)
#else
#define TIT_KEPT_BITS UINT64_MAX
#endif

/* The powers that the cells of each row are multiplied by, and those of the inverses, for sums that begin lower. */
typedef struct tit_powers {
    uint32_t a[TIT_MAX_WORD_HEIGHT];
    uint32_t b[TIT_MAX_WORD_HEIGHT];
    uint32_t inverse_a[TIT_MAX_WORD_HEIGHT];
    uint32_t inverse_b[TIT_MAX_WORD_HEIGHT];
} tit_powers;

void tit_set_powers(tit_powers *p);

/* Reads the columns of a word from its cells. */
void tit_read_columns(const tit_words *found, const tit_word *w, const tit_powers *powers);

/* Whether tit_read_box can be used at all, which needs vectors. */
bool tit_can_read_boxes(const tit_view *view);

/* A bit for each pixel in the box of a word and some beside it, as in the maps of a picture. */
typedef struct tit_box_bits {
    const uint64_t *rows; /* from the first of the box on */
    size_t stride;
    uint32_t first; /* the bit of the first column, which is not the first of the row */
    bool are_marks; /* the word's own ones, or else what is ground */
} tit_box_bits;

/*
 * Fills the cells of a word whose marks all have its base, and its columns, straight from its box in the picture. False
 * when that cannot be done; its cells are of no use then. With the ground alone it needs a box in which nothing else
 * lies, and no ground of another colour.
 */
bool tit_read_box(const tit_words *found, const tit_word *w, const tit_box_bits *bits, const tit_powers *powers);

#endif
