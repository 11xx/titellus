#ifndef TIT_PHOTO_SLOPED_H
#define TIT_PHOTO_SLOPED_H

#include "deep_group.h"

/*
 * Codes the groups of a deep photograph quickly, in the way of photo_slopes.h, and what they share. There is more than
 * one group, and each has an output. The file is the same for any number of threads. False when memory runs out.
 */
bool tit_code_sloped(const tit_deep_groups *g, tit_pool *pool, tit_bits *shared, tit_bits *groups);

#endif
