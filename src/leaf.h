#ifndef TIT_LEAF_H
#define TIT_LEAF_H

#include "slice.h"

/*
 * Slices that follow each other and are shown by one frame, with the sheets that it takes its patches from. Of each
 * slice a leaf keeps only what the file will say: letters that no slice before had, places, steps of the ground, and
 * the pixels of photographs and maps.
 */
typedef struct tit_leaf tit_leaf;

typedef enum tit_leaf_result {
    TIT_LEAF_TOOK, /* the slice, which is of no more use */
    TIT_LEAF_IS_FULL, /* the leaf has to be written first, and begun anew */
    TIT_LEAF_STOPPED, /* as the caller wants it */
    TIT_LEAF_FAILED, /* memory has run out */
} tit_leaf_result;

/*
 * Null when memory runs out. A leaf takes no slice more once what it needs to be written comes to so many bytes and it
 * has so many rows, or to twice the bytes, or when it holds as much as a frame can.
 */
tit_leaf *tit_open_leaf(size_t most, uint32_t least_rows, bool (*cancelled)(void *context), void *context);
void tit_close_leaf(tit_leaf *leaf);

/* Takes the next slice. */
tit_leaf_result tit_leaf_add(tit_leaf *leaf, tit_slice *slice);

bool tit_leaf_is_clear(const tit_leaf *leaf);

/* The rows that it has. */
uint32_t tit_leaf_rows(const tit_leaf *leaf);

/* How the picture goes on around a leaf. */
typedef struct tit_leaf_place {
    bool is_part;
    bool goes_on; /* behind it */
    bool has_alpha;
} tit_leaf_place;

/* Adds the frames to a file, whose parts belong to the pool. The leaf has to stay until the file is made. */
bool tit_code_leaf(tit_leaf *leaf, tit_pool *pool, const tit_leaf_place *place, tit_file *file);

/* Forgets all slices, for those behind them. */
bool tit_empty_leaf(tit_leaf *leaf);

#endif
