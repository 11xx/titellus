#ifndef TIT_LONG_H
#define TIT_LONG_H

#include "titellus.h"
#include "view.h"

/*
 * Pages of any length. Threads find out side by side what slices of a page hold, one of them at a time puts that
 * together in the order of the slices, and what has been gathered is written whenever it takes enough memory. So the
 * file follows from the page and the limit for memory alone, and no more than a few slices of pixels are there at once.
 */
typedef struct tit_long {
    const titellus_rows *rows; /* or null, when the pixels are there already */
    tit_view view; /* its pixels are null when there are rows */
    bool has_alpha;
    uint32_t threads;
    const titellus_options *options; /* or null */
    const titellus_sink *sink;
} tit_long;

/* Whether a picture is long enough for this. A limit for memory makes shorter ones so. */
bool tit_is_long(uint32_t width, uint32_t height, const titellus_options *options);

titellus_status tit_write_long(const tit_long *page);

#endif
