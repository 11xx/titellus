#ifndef TIT_PACKING_H
#define TIT_PACKING_H

#include <stdbool.h>
#include <stdint.h>

/* A box that gets its place on a sheet. */
typedef struct tit_box {
    uint32_t width; /* at least 1, and at most the limit */
    uint32_t height;
    uint32_t x;
    uint32_t y;
} tit_box;

/*
 * Places the boxes one after the other as high up as they fit, and as far to the left, on a sheet that is no wider than
 * the limit. It gets densest when tall ones come first. False when memory runs out.
 */
bool tit_pack_boxes(tit_box *boxes, uint32_t count, uint32_t limit);

#endif
