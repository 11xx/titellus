#ifndef TIT_PHOTO_QUICK_H
#define TIT_PHOTO_QUICK_H

#include "photo.h"

/*
 * Codes large pictures in a seventh of the time that photo_weighted.h takes, for a tenth more bytes: with the levels of
 * photo_fixed.h, a plan that rests on a few rows of some groups, and prefix codes. The tree has more nodes than the
 * format allows some pictures of less than 1 << 14 pixels.
 */
bool tit_photo_code_quickly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim, bool plain);

#endif
