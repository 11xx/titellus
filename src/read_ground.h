#ifndef TIT_READ_GROUND_H
#define TIT_READ_GROUND_H

#include "read_direct.h"

/*
 * The pixels of one group of a frame with a palette, told by the rows that differ from the one above. Such a frame is
 * mostly the ground that a page stands on, so little is left of it, and any thread can paint any rows from that.
 */
typedef struct tit_ground_change {
    uint32_t y; /* on the frame */
    uint32_t from; /* the first byte of the part that changes */
    uint32_t bytes;
    const uint8_t *pixels;
} tit_ground_change;

typedef struct tit_ground {
    tit_area part; /* of the frame */
    tit_ground_change *changes;
    uint32_t count;
    uint32_t capacity;
    struct tit_ground_store *stores; /* what holds the pixels, the latest one first */
} tit_ground;

/*
 * Reads a part of a group. Rows that tops lists, in rising order, are told whole, so that painting can begin at them.
 * fits stays false when the frame has to be drawn in another way. The ground has to be closed in any case.
 */
titellus_status tit_ground_read(const tit_direct *direct, uint32_t group, tit_area part, const uint32_t *tops,
                                uint32_t top_count, tit_ground *ground, bool *fits);
void tit_ground_close(tit_guard *guard, tit_ground *ground);

/* The place in changes of a row that was among tops. */
uint32_t tit_ground_find(const tit_ground *ground, uint32_t y);

#endif
