#ifndef TIT_PACKING_H
#define TIT_PACKING_H

#include <stdbool.h>
#include <stdint.h>

/* A box that gets its place on a sheet. */
typedef struct tit_box {
    uint32_t width; /* at least 1, and at most the limit of the sheet */
    uint32_t height;
    uint32_t x;
    uint32_t y;
} tit_box;

/* The sheet that boxes are placed on. */
typedef struct tit_packing {
    uint32_t limit; /* columns that it has at most */
    uint32_t top; /* row from which on it is free */
    uint32_t grid; /* a power of 2: pixels between lines that no smaller box may lie across; or 0 */
} tit_packing;

/* The first place from this one on where so many pixels do not lie across a line, if they can. */
static inline uint32_t tit_clear_of_lines(uint32_t at, uint32_t size, uint32_t grid) {
    const uint32_t inside = at & (grid - 1U);
    return (grid == 0U || size > grid || inside + size <= grid) ? at : at - inside + grid;
}

/*
 * Places the boxes one after the other as high up as they fit, and as far to the left. The sheet gets densest when tall
 * ones come first. False when memory runs out.
 */
bool tit_pack_boxes(tit_box *boxes, uint32_t count, const tit_packing *sheet);

#endif
