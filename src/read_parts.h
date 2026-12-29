#ifndef TIT_READ_PARTS_H
#define TIT_READ_PARTS_H

#include "read_draw.h"

/*
 * Draws a part of the picture. Where frames lie below each other over all the width, as this library writes long
 * pages, each is drawn as if it were the only one, and what lies elsewhere is not looked at.
 */
titellus_status tit_draw_parts(tit_drawing *drawing, const tit_output *output);

#endif
