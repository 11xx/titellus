#ifndef TIT_VIEW_H
#define TIT_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct tit_deep;
struct tit_format;

/* The caller's picture, or what stands for it. */
typedef struct tit_view {
    const uint8_t *pixels;
    size_t stride;
    uint32_t width;
    uint32_t height;
    uint32_t bytes; /* of a pixel, 3 or 4 */
    uint32_t ignored; /* bits of a loaded pixel to set, for a byte that has no meaning */
    bool is_swapped; /* blue comes first */
    const struct tit_format *format; /* what the file will say about its samples */
    struct tit_deep *deep; /* what the pixels stand for, see deep.h, or null when they are the caller's */
} tit_view;

/* The pixel as four bytes in the order of the source. */
static inline uint32_t tit_view_pixel(const tit_view *v, uint32_t x, uint32_t y) {
    const uint8_t *p = v->pixels + y * v->stride + (size_t)x * v->bytes;
    const uint32_t low = (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U;
    return (v->bytes == 4U) ? (low | (uint32_t)p[3] << 24U | v->ignored) : (low | v->ignored);
}

/* Loads some pixels of a row with red in the lowest byte, whatever the order of the source. */
void tit_load_pixels(const tit_view *v, uint32_t x, uint32_t y, uint32_t count, uint32_t *restrict to);

#endif
