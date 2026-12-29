#ifndef TIT_LAYOUT_H
#define TIT_LAYOUT_H

#include "titellus.h"

/* What the layouts say about the bytes of a pixel. */
static inline bool tit_is_layout(titellus_layout layout) {
    return layout >= TITELLUS_RGB && layout <= TITELLUS_BGR;
}

static inline uint32_t tit_layout_bytes(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

static inline bool tit_layout_has_alpha(titellus_layout layout) {
    return layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
}

static inline bool tit_layout_is_swapped(titellus_layout layout) {
    return layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
}

#endif
