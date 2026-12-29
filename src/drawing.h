#ifndef TIT_DRAWING_H
#define TIT_DRAWING_H

#include "frame.h"
#include "pool.h"
#include "view.h"

/*
 * Maps, diagrams and other pictures with few colours in any one part, however many there are in all: each group has a
 * palette of its own. A pixel is written as a place in it, in a context that a tree finds from its neighbours.
 */
enum {
    TIT_DRAWING_GROUP = 256, /* the largest one that is used */
};

/*
 * The best size of groups. In small ones, palettes are smaller, and readers with many lanes and threads have enough of
 * them; large drawings repeat too much from group to group.
 */
uint32_t tit_drawing_group_dim(uint32_t width, uint32_t height);

typedef struct tit_drawing {
    tit_frame frame; /* without its sections */
    const uint32_t *cells; /* row by row, 0 in alpha; or null */
    const tit_view *view; /* where there are no cells */
    const struct tit_deep *deep; /* what cells stand for that are colours of a stand-in, see deep.h, or null */
    uint64_t area; /* of what the cells were taken from, if some that is even was left out */
    size_t limit; /* bytes that another way takes, or 0 when there is none */
} tit_drawing;

/*
 * Adds the frame. When some group has too many colours for this, or the frame will clearly take more than the limit,
 * nothing is added and fits becomes false. False when memory runs out.
 */
bool tit_add_drawing(tit_file *file, tit_pool *pool, const tit_drawing *drawing, bool *fits);

#endif
