#ifndef TIT_PHOTO_LIGHT_H
#define TIT_PHOTO_LIGHT_H

#include "photo_plan.h"
#include "photo_stream_lanes.h"
#include "pool.h"

/*
 * For each cell of each channel: the code as a packed number has it, and in the upper half all ones for the gradient.
 */
typedef uint32_t tit_light_places[TIT_PHOTO_CELLS];

typedef struct tit_light_photo {
    const tit_pixels *pixels;
    const tit_transform *transforms; /* of each group */
    uint32_t channels;
    uint32_t group_dim;
    const tit_stream_codes *codes;
    uint32_t code_count;
    tit_light_places places;
} tit_light_photo;

/*
 * Writes groups whose channels all are light, eight at once and from their ends, so that what is known of a sample is
 * found just before it is written and never leaves the nearest caches. Each group is appended to its header in out. The
 * bytes are those of the general way. False when memory runs out.
 */
bool tit_light_write(const tit_light_photo *photo, tit_pool *pool, tit_bits *out);

/* Whether the processor can, and enough groups for each thread make it worth while. */
bool tit_light_suits(uint32_t groups, uint32_t threads);

#endif
