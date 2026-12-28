#ifndef TIT_PNG_FILE_H
#define TIT_PNG_FILE_H

#include "titellus.h"

/* PNG pictures with their pixels exactly as they are stored. Both functions return null, or what went wrong. */

/*
 * The pixels are RGB or RGBA, and free releases them. Palettes and grey are turned into RGB. A picture with colours
 * other than sRGB is refused unless any colours will do.
 */
const char *load_png(const char *path, bool any_colours, titellus_picture *picture, uint8_t **pixels);
const char *save_png(const char *path, const titellus_picture *picture);

#endif
