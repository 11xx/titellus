#ifndef TIT_PAIR_ORDER_H
#define TIT_PAIR_ORDER_H

#include <stdbool.h>
#include <stdint.h>

/*
 * How photographs write two differences as one number: a place in a palette of pairs. The first ones fill a rectangle
 * around 0, which doubles seven times, in both directions by turns. Each half that is added has eight cells of pairs in
 * a row, so a token names a cell and raw bits a place in it, and pairs can be worked out without a table.
 */
enum {
    TIT_PAIR_BITS = 6,
    TIT_PAIR_SIDE = 1 << TIT_PAIR_BITS, /* of the last rectangle: differences from half of it below 0 on */
    TIT_PAIR_PLACE_BITS = 2 * TIT_PAIR_BITS,
    TIT_PAIRS = 1 << TIT_PAIR_PLACE_BITS,
    TIT_PAIR_SPLIT_BITS = 5,
    TIT_PAIR_SPLIT = 1 << TIT_PAIR_SPLIT_BITS, /* pairs with tokens of their own */
    TIT_PAIR_RING_BITS = 4,
    TIT_PAIR_RING = 1 << TIT_PAIR_RING_BITS, /* cells of a ring */
    TIT_PAIR_CELLS = TIT_PAIR_SPLIT + (TIT_PAIR_PLACE_BITS - TIT_PAIR_SPLIT_BITS) * TIT_PAIR_RING,

    /* Behind the order, each group lists other pairs that it has. */
    TIT_PAIR_OTHER_BITS = TIT_PAIR_PLACE_BITS - TIT_PAIR_RING_BITS, /* raw ones in the cells of those */
    TIT_PAIR_OTHER_CELLS = 16,
    TIT_PAIR_OTHERS = TIT_PAIR_OTHER_CELLS << TIT_PAIR_OTHER_BITS, /* at most */
    TIT_PAIR_TOKENS = TIT_PAIR_CELLS + TIT_PAIR_OTHER_CELLS,

    TIT_PAIR_LEVELS = 6,
};

/* Its first pair, the smallest of both differences, and how it is filled: the first difference is the faster one. */
typedef struct tit_pair_cell {
    int8_t first;
    int8_t second;
    uint8_t first_bits; /* of the width in that direction */
    uint8_t bits; /* of the number of its pairs */
} tit_pair_cell;

tit_pair_cell tit_pair_cell_of(uint32_t token);

/* Fills in both differences of all pairs. */
void tit_pair_list(int16_t first[TIT_PAIRS], int16_t second[TIT_PAIRS]);

/*
 * The level of the channel before says how many of these the largest of three slopes above a pixel exceeds: from upper
 * left to up, from there to upper right, and to the one over that. The level of a pair is found in the same way from
 * how far that channel is off its gradient.
 */
extern const uint8_t tit_pair_slope_limits[TIT_PAIR_LEVELS - 1];
extern const uint8_t tit_pair_error_limits[TIT_PAIR_LEVELS - 1];

#endif
