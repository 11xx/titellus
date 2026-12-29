#ifndef TIT_READ_OUTPUT_H
#define TIT_READ_OUTPUT_H

#include "layout.h"
#include "read_frame.h"

/* Where the pixels of a picture go, after turning it as its orientation says. */
typedef struct tit_output {
    uint8_t *origin; /* of the pixel at the start of area */
    ptrdiff_t step_x; /* bytes to the next one on a row of the coded picture */
    ptrdiff_t step_y;
    titellus_layout layout;
    tit_area area; /* of the coded picture */
    uint32_t colours;
    int32_t colour_scale; /* brings samples to 8 bits, or 0 where that takes rounding */
    int32_t alpha_scale; /* to those of the colours */
    int32_t most; /* the largest sample of a picture of more than 8 bits, or 255 */
    int32_t alpha; /* the plane that holds it, or TIT_NO_ALPHA */
} tit_output;

/* The size of the picture as it is shown. */
void tit_output_size(const tit_picture_header *picture, uint32_t *width, uint32_t *height);

/* rectangle counts pixels of the picture as it is shown. */
tit_output tit_output_open(const tit_picture_header *picture, titellus_rectangle rectangle, titellus_layout layout,
                           uint8_t *pixels, size_t stride);

/* Writes the part of planes that begins at from. area is where it lies on the coded picture. */
void tit_output_write(const tit_output *output, const tit_plane *planes, uint32_t from_left, uint32_t from_top,
                      tit_area area);

#endif
