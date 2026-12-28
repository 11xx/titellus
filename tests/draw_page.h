#ifndef TIT_DRAW_PAGE_H
#define TIT_DRAW_PAGE_H

#include "titellus.h"

/*
 * A picture made up from a number, always the same one: a page with letters, boxes, slopes, photographs and maps on it,
 * any of them or none. Its sides are at most most_side, and often lie next to those at which the format changes
 * something. malloc holds the pixels, whose rows have some bytes between them. Ends the program when memory runs out.
 */
titellus_picture draw_page(uint32_t seed, uint32_t most_side);

/* The same for one photograph without alpha, large enough for the way in which the library writes large ones. */
titellus_picture draw_photograph(uint32_t seed, uint32_t most_side);

/* The four channels of a pixel, with 255 for an alpha that is not there. */
void page_pixel(const titellus_picture *picture, uint32_t x, uint32_t y, uint8_t rgba[4]);

/* How many frames a sound file has that is not in a container. */
uint32_t count_frames(const uint8_t *file, size_t size);

#endif
