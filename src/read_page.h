#ifndef TIT_READ_PAGE_H
#define TIT_READ_PAGE_H

#include "pool.h"
#include "read_direct.h"
#include "read_touch.h"

/* What has to be done before patches can be put on. Costs are about nanoseconds. */
typedef struct tit_page_pieces {
    uint32_t count;
    void *context;
    tit_task run; /* works on the next piece, and on others that belong to it */
    bool (*is_done)(void *context, uint32_t piece); /* some time after it was run first */
    uint64_t (*cost)(void *context, uint32_t piece); /* which falls from piece to piece */
    uint64_t (*cost_of_ground)(const tit_read_frame *frame, uint32_t group);
    uint64_t (*needs)(void *context, const tit_patch_source *source); /* by patches from there; see tit_page_piece */
} tit_page_pieces;

/* The bit of a piece in a set of them. The last one stands for all pieces from there on. */
static inline uint64_t tit_page_piece(uint32_t piece) {
    return UINT64_C(1) << ((piece < 63U) ? piece : 63U);
}

/*
 * Draws a frame with a palette and its patches the short way. Threads read its groups side by side, and each paints
 * strips of whole rows of the picture with all that lies on them.
 */
typedef struct tit_page {
    const tit_direct *direct;
    const tit_direct *below; /* what is added to all of it, or null */
    tit_area area; /* of the frame */
    tit_page_pieces pieces;
    _Atomic bool *failed; /* set when the frame has to be drawn in another way */
    tit_touch *touch; /* the memory of the output by its rows; only for several threads */
    bool is_last; /* the pool is not needed any more afterwards */
} tit_page;

/* pool may be null. */
titellus_status tit_page_draw(const tit_page *page, tit_pool *pool);

#endif
