#ifndef TIT_NEIGHBOURS_H
#define TIT_NEIGHBOURS_H

#include <stddef.h>
#include <stdint.h>

/* A row of a group, and the one above; at the edges the format repeats what is nearest. */
typedef struct tit_pixel_row {
    const uint16_t *here;
    const uint16_t *above; /* null in the first row */
    uint32_t width;
} tit_pixel_row;

typedef struct tit_neighbours {
    uint32_t left;
    uint32_t up;
    uint32_t up_left;
    uint32_t up_right;
} tit_neighbours;

static inline tit_neighbours tit_look_around(const tit_pixel_row *r, uint32_t x) {
    if (r->above == NULL) {
        const uint32_t left = (x > 0U) ? r->here[x - 1U] : 0U;
        return (tit_neighbours){left, left, left, left};
    }
    const uint32_t up = r->above[x];
    const uint32_t left = (x > 0U) ? r->here[x - 1U] : up;
    return (tit_neighbours){
        .left = left,
        .up = up,
        .up_left = (x > 0U) ? r->above[x - 1U] : left,
        .up_right = (x + 1U < r->width) ? r->above[x + 1U] : up,
    };
}

#endif
