#ifndef TIT_PHOTO_PAIRS_ROWS_H
#define TIT_PHOTO_PAIRS_ROWS_H

#include "photo_fixed.h"
#include "photo_pairs_plan.h"

/* Turns rows of a group into the numbers of photo_pairs.h. */
enum { TIT_PAIR_CHANNELS = 3 };

/* A row of numbers: those of the first channel behind their level, and the places of pairs behind theirs. */
typedef struct tit_pair_row {
    uint16_t chief[TIT_FIXED_STRIDE];
    uint16_t places[TIT_FIXED_STRIDE]; /* TIT_PAIR_FAR for a pair outside the order */
    int16_t errors[2][TIT_FIXED_STRIDE];
    bool has_zeros; /* two of them in a pair */
} tit_pair_row;

/* The rows of a channel around the one that is described, with a pixel more on each side. */
typedef struct tit_channel_rows {
    const int16_t *at;
    const int16_t *up;
    const int16_t *over; /* the row above that */
} tit_channel_rows;

void tit_pair_describe(tit_pair_row *row, const tit_channel_rows rows[TIT_PAIR_CHANNELS], uint32_t width, bool plain);

/* The level of a pair from what is described of the first channel. */
uint32_t tit_pair_level(uint32_t chief);

#endif
