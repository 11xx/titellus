#ifndef TIT_DEEP_PAGE_H
#define TIT_DEEP_PAGE_H

#include "titellus.h"

/* How the samples of a page with 8 bits become deeper ones. */
typedef enum deep_curve {
    DEEP_EVEN, /* as many times as large: 257 times for 16 bits */
    DEEP_ROUNDED, /* spread over the range and rounded */
    DEEP_BENT, /* so that equal differences become different ones */
    DEEP_NOISY, /* with noise in the bits that are new */
} deep_curve;

enum {
    DEEP_CURVES = DEEP_NOISY + 1,
};

/*
 * The same page in any layout, with this many bits a sample. malloc holds the pixels, whose rows have odd distances.
 * Grey is the green of the page. Ends the program when memory runs out.
 */
titellus_picture deepen_page(const titellus_picture *page, titellus_layout layout, uint32_t bits, deep_curve curve);

uint32_t deep_samples(titellus_layout layout);
bool deep_is_wide(titellus_layout layout);
bool deep_is_grey(titellus_layout layout);
bool deep_has_alpha(titellus_layout layout);

/* Red, green, blue and alpha of a pixel in any layout, with the largest sample for an alpha that is not there. */
void deep_pixel(const uint8_t *pixels, size_t stride, titellus_layout layout, uint32_t most, uint32_t x, uint32_t y,
                uint32_t rgba[4]);

/* A colour profile of at least 132 bytes: a header that readers know, curves, and bytes of all kinds. */
void make_profile(uint8_t *to, uint32_t size, bool is_grey);

#endif
