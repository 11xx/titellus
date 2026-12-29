#ifndef TIT_PNG_FILE_H
#define TIT_PNG_FILE_H

#include "titellus.h"

/* PNG pictures with their samples exactly as they are stored. Both functions return null, or what went wrong. */

/* A picture with all that it points to, once it does not move any more. Zeroed at first, and released at the end. */
typedef struct png_picture {
    titellus_picture picture;
    titellus_colour colour;
    uint8_t *pixels;
    uint8_t *profile;
} png_picture;

/*
 * The layout is one of RGB or grey, of 8 or 16 bits. Palettes are turned into RGB. Samples that stand for fewer bits
 * than 16, as the chunk sBIT says, become numbers of so many bits, and come back when they are saved. A picture whose
 * colours a JPEG XL file cannot name is refused, unless any colours will do: they are taken for sRGB.
 */
const char *load_png(const char *path, bool any_colours, png_picture *out);
const char *save_png(const char *path, const titellus_picture *picture);
void close_png(png_picture *picture);

#endif
