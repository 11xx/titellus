#ifndef TIT_PHOTO_LANES_H
#define TIT_PHOTO_LANES_H

#include "photo_rows.h"

/*
 * The weighted predictor for up to eight rows in lock step, each two pixels behind the row above it, which is as
 * close as the neighbours to the upper right allow. Needs AVX2, a row above and TIT_LANES_WIDTH pixels.
 */
enum {
    TIT_LANES_WIDTH = 16,
};

void tit_lanes_weigh(tit_strip *strip, uint32_t channel, uint32_t width);

/*
 * Fills in cells and numbers from a row's second pixel on. For a channel that has one before it, gradients must still
 * be those of that one.
 */
void tit_lanes_describe(tit_strip *strip, uint32_t channel, uint32_t row, uint32_t width);

/* Reads and transforms a row. May write as many numbers behind it as padding allows. */
void tit_lanes_load(const tit_photo_group *group, uint32_t y, int16_t *const rows[TIT_PHOTO_CHANNELS]);

/* Goes on from x as far as whole vectors allow, and returns the sizes of the gradient's errors in quarters of a bit. */
uint32_t tit_lanes_rough_bits(const int16_t *row, const int16_t *up, uint32_t *x, uint32_t width);

#endif
