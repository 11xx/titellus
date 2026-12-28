#ifndef TIT_PHOTO_FIXED_H
#define TIT_PHOTO_FIXED_H

#include "photo_rows.h"

/*
 * The gradient needs nothing but the pixels around, so that a whole row is guessed at once. How far it may be off is
 * told by a level: that of the steeper of the two slopes it is made of, and on top that of the steeper of two slopes
 * further out, from up to its right and from left to its left.
 */
enum {
    TIT_INNER_LIMITS = 3,
    TIT_OUTER_LIMITS = 2,
    TIT_FIXED_LEVELS = TIT_INNER_LIMITS + TIT_OUTER_LIMITS + 1,
    TIT_FIXED_STRIDE = TIT_MAX_GROUP_DIM + 2 * TIT_PHOTO_PADDING,
};

/* A slope counts one level for each of these that it is steeper than. */
extern const uint8_t tit_inner_limits[TIT_INNER_LIMITS];
extern const uint8_t tit_outer_limits[TIT_OUTER_LIMITS];

/* What comes of one row of one channel. */
typedef struct tit_fixed_row {
    int16_t errors[TIT_FIXED_STRIDE];
    uint16_t levels[TIT_FIXED_STRIDE];
} tit_fixed_row;

/*
 * at and up are a row of samples and the one above it, with TIT_PHOTO_PADDING numbers before and behind that may be
 * changed. What lies above the first row of a group is not looked at.
 */
void tit_fixed_describe(tit_fixed_row *row, int16_t *at, int16_t *up, bool is_first, uint32_t width, bool plain);

#endif
