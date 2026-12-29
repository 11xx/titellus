#ifndef TIT_LAYOUT_H
#define TIT_LAYOUT_H

#include "titellus.h"

/* What the layouts say about the samples of a pixel. */
static inline bool tit_is_layout(titellus_layout layout) {
    return layout >= TITELLUS_RGB && layout <= TITELLUS_GREY_ALPHA16;
}

/* Those of colour with 8 bits, for which there are short ways. */
static inline bool tit_layout_is_usual(titellus_layout layout) {
    return layout <= TITELLUS_BGR;
}

static inline bool tit_layout_is_wide(titellus_layout layout) {
    return layout >= TITELLUS_RGB16;
}

static inline bool tit_layout_is_grey(titellus_layout layout) {
    return layout == TITELLUS_GREY || layout == TITELLUS_GREY_ALPHA || layout >= TITELLUS_GREY16;
}

static inline bool tit_layout_has_alpha(titellus_layout layout) {
    return layout == TITELLUS_RGBA || layout == TITELLUS_BGRA || layout == TITELLUS_GREY_ALPHA ||
           layout == TITELLUS_RGBA16 || layout == TITELLUS_BGRA16 || layout == TITELLUS_GREY_ALPHA16;
}

static inline bool tit_layout_is_swapped(titellus_layout layout) {
    return layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR || layout == TITELLUS_BGRA16;
}

static inline uint32_t tit_layout_bytes(titellus_layout layout) {
    static const uint8_t bytes[] = {
        [TITELLUS_RGB] = 3,          [TITELLUS_RGBA] = 4,   [TITELLUS_RGBX] = 4,   [TITELLUS_BGRA] = 4,
        [TITELLUS_BGRX] = 4,         [TITELLUS_BGR] = 3,    [TITELLUS_GREY] = 1,   [TITELLUS_GREY_ALPHA] = 2,
        [TITELLUS_RGB16] = 6,        [TITELLUS_RGBA16] = 8, [TITELLUS_BGRA16] = 8, [TITELLUS_GREY16] = 2,
        [TITELLUS_GREY_ALPHA16] = 4,
    };
    return bytes[layout];
}

#endif
