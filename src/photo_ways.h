#ifndef TIT_PHOTO_WAYS_H
#define TIT_PHOTO_WAYS_H

#include "photo_rows.h"
#include "pool.h"

/*
 * Finds the channels of a sheet that are better written with the gradient alone. A reader is through with these in
 * about half the time, as it need not weigh any guesses for them, but they mostly take a few more bytes: so many
 * channels are taken as add little to the whole sheet, by what some rows of each group say. False when memory runs out.
 */
bool tit_photo_choose_ways(bool is_light[TIT_PHOTO_CHANNELS], tit_pool *pool, const tit_pixels *pixels,
                           uint32_t group_dim, bool plain);

#endif
