#ifndef TIT_COLOUR_TRANSFORM_H
#define TIT_COLOUR_TRANSFORM_H

#include <stdbool.h>
#include <stdint.h>

/* The transforms of three channels that the format has, by its own numbers. */

/* Fills three planes with what a transform makes of some colours: cells as in photo.h, or red in the lowest byte. */
void tit_transform_colours(const uint32_t *pixels, uint32_t count, uint32_t type, bool are_cells,
                           int16_t *const planes[3]);

/*
 * Chooses the one that lets the gradient leave least. Every step-th row from the second one on is looked at, with the
 * one above it. planes has room for all of the pixels.
 */
uint32_t tit_choose_transform(const uint32_t *pixels, uint32_t width, uint32_t height, uint32_t step, bool are_cells,
                              int16_t *const planes[3]);

#endif
