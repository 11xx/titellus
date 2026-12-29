#ifndef TIT_RECORD_MOVES_H
#define TIT_RECORD_MOVES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Finds what a frame of a recording has in common with an earlier one, at the same place or moved up or down, as a few
 * rectangles. Pictures are rows of pixels of four bytes without gaps, whose fourth byte is always the same.
 */
enum {
    TIT_STRIP = 64, /* pixels of a row that are looked at together */
};

typedef struct tit_move {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t from_x;
    uint32_t from_y;
} tit_move;

typedef struct tit_moves {
    tit_move *items; /* they may overlap */
    size_t capacity;
    uint32_t count;
    uint64_t shifted; /* pixels of those that come from another place */
} tit_moves;

typedef struct tit_move_finder tit_move_finder;

/* Null when memory runs out. */
tit_move_finder *tit_move_finder_open(uint32_t width, uint32_t height);
void tit_move_finder_close(tit_move_finder *finder);

/* Says that the earlier picture has other pixels from now on. */
void tit_move_finder_forget(tit_move_finder *finder);

/* The same when these are those that tit_find_moves got last. */
void tit_move_finder_advance(tit_move_finder *finder);

/* Replaces moves. False when memory runs out. */
bool tit_find_moves(tit_move_finder *finder, const uint32_t *now, const uint32_t *before, tit_moves *moves);

/* Copies the pixels that no move covers, and gives all others one colour that is common among these. */
void tit_mask_moves(const uint32_t *now, uint32_t width, uint32_t height, const tit_moves *moves, uint32_t *masked);

/* The pixels that no move covers, about. */
uint64_t tit_uncovered(const tit_move_finder *finder);

#endif
