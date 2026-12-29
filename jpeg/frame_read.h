#ifndef TIJ_FRAME_READ_H
#define TIJ_FRAME_READ_H

#include "jpeg_data.h"
#include "pool.h"

/*
 * Reads a codestream that holds a JPEG. What the recipe says is there already; this adds the size, the sampling
 * factors, the tables of quantisation and all coefficients. profile, which has to be null, gets the colour
 * profile if there is one, in memory from malloc that the caller frees, also after a failure.
 */
titellus_status tij_frame_read(tit_guard *guard, tit_pool *pool, const uint8_t *data, size_t size, tij_jpeg *jpeg,
                               uint8_t **profile, size_t *profile_size);

#endif
