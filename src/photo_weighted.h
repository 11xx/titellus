#ifndef TIT_PHOTO_WEIGHTED_H
#define TIT_PHOTO_WEIGHTED_H

#include "photo.h"

/*
 * The slower and smaller of the two ways to code a photograph: the weighted guess of the format, whose own errors say
 * in which of many ANS codes a number is written. Channels of sheets that lose little by it do without, see
 * photo_ways.h.
 */
bool tit_photo_code_weighted(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                             bool plain);

#endif
