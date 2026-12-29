#ifndef TIT_PNG_FILE_H
#define TIT_PNG_FILE_H

#include "titellus.h"

/*
 * PNG pictures with their samples exactly as they are stored, some rows at a time, so that pages of any length take
 * little memory. What goes wrong is told as the rest of a sentence, or null when nothing has.
 */
typedef struct png_source png_source;

/*
 * The layout is one of RGB or grey, of 8 or 16 bits. Palettes are turned into RGB. Samples that stand for fewer bits
 * than 16, as the chunk sBIT says, become numbers of so many bits, and come back when they are saved. A picture whose
 * colours a JPEG XL file cannot name is refused, unless any colours will do: they are taken for sRGB. Pictures that
 * are interlaced or have such samples are in memory whole. What the rows point to lasts as long as the source.
 */
const char *open_png(const char *path, bool any_colours, png_source **source, titellus_rows *rows);

/* Says what went wrong while the rows were read. Null is allowed. */
const char *close_png(png_source *source);

/* Writes rows of the same layouts, of which it asks for so many at a time. */
const char *save_png(const char *path, const titellus_rows *rows, uint32_t rows_at_once);

#endif
