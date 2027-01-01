#ifndef TIT_COLOUR_TRANSFORM_H
#define TIT_COLOUR_TRANSFORM_H

#include <stdbool.h>
#include <stdint.h>

/* The transforms of three channels that the format has, by its own numbers. */

/* Fills three planes with what a transform makes of some colours: cells as in photo.h, or red in the lowest byte. */
void tit_transform_colours(const uint32_t *pixels, uint32_t count, uint32_t type, bool are_cells,
                           int16_t *const planes[3]);

/* Bits for what the gradient leaves of each so many-th row of a plane, about, from the second on. */
float tit_price_plane(const int16_t *samples, uint32_t width, uint32_t height, uint32_t step);

/*
 * Chooses the one that lets the gradient leave least, and says how many bits that takes. planes has room for all of the
 * pixels, which are no cells. False when memory runs out.
 */
bool tit_choose_transform(const uint32_t *pixels, uint32_t width, uint32_t height, int16_t *const planes[3],
                          uint32_t *type, float *bits);

#endif
