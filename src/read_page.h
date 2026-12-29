#ifndef TIT_READ_PAGE_H
#define TIT_READ_PAGE_H

#include "pool.h"
#include "read_direct.h"

/*
 * Draws a frame with a palette and its patches the short way. Threads read its groups side by side, and each paints
 * strips of whole rows of the picture with all that lies on them. A strip begins with the first row that starts in
 * another large page: threads that touch the same new page at once would each have it cleared.
 */
typedef struct tit_page {
    const tit_direct *direct;
    const tit_direct *below; /* what is added to all of it, or null */
    tit_area area; /* of the frame */
    tit_task prepare; /* what has to be done before patches can be put on, in pieces */
    void *prepare_context;
    uint32_t prepare_count;
    _Atomic bool *failed; /* set when the frame has to be drawn in another way */
} tit_page;

/* pool may be null. */
titellus_status tit_page_draw(const tit_page *page, tit_pool *pool);

#endif
