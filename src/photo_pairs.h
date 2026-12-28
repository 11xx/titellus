#ifndef TIT_PHOTO_PAIRS_H
#define TIT_PHOTO_PAIRS_H

#include "photo.h"

/*
 * Codes large photographs with two numbers for each pixel instead of three: the first channel, and both others as one
 * pair in the order of pair_order.h. Every number is a code of a few bits and raw bits behind it, in a code that is
 * known before the row is read, so that files are read more than twice as fast as those of photo_quick.h.
 */
typedef enum tit_pairs_result {
    TIT_PAIRS_DONE = 0,
    TIT_PAIRS_NO_MEMORY,
    TIT_PAIRS_UNSUITED, /* the other way makes less of the picture */
    TIT_PAIRS_DOUBTFUL, /* it is done, but larger than expected, and the other way may make less of it */
} tit_pairs_result;

/*
 * For pixels without alpha. Only when the result is TIT_PAIRS_DONE or TIT_PAIRS_DOUBTFUL is there
 * something to release. With always set, the
 * other way is not asked, and only a group with too many kinds of pairs is unsuited.
 */
tit_pairs_result tit_photo_code_pairs(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                      bool plain, bool always);

#endif
