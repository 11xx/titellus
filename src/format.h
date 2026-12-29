#ifndef TIT_FORMAT_H
#define TIT_FORMAT_H

#include "entropy.h"
#include "pool.h"
#include "titellus.h"

/* What the header of a file says about its samples and colours. */
typedef struct tit_format {
    uint32_t bits; /* of a sample */
    bool is_grey;
    bool has_alpha;
    bool is_multiplied;
    titellus_colour colour;
} tit_format;

enum {
    TIT_SRGB_PRIMARIES = 1, /* numbers of H.273 */
    TIT_SRGB_TRANSFER = 13,
    TIT_UNKNOWN_COLOUR = 2,
    TIT_NARROW_BITS = 12, /* of samples that stay in 16 bits with a sign, whatever is made of them */
};

/* sRGB with 8 bits. */
static inline tit_format tit_usual_format(bool has_alpha) {
    return (tit_format){
        .bits = 8U,
        .has_alpha = has_alpha,
        .colour = {.primaries = TIT_SRGB_PRIMARIES, .transfer = TIT_SRGB_TRANSFER},
    };
}

/* Whether a header can say this. A profile has to be one for as many channels, and as long as it says itself. */
bool tit_format_is_sound(const tit_format *format);

/* Appends what the header says from the depth of samples on. False when memory runs out. */
bool tit_put_format(tit_bits *out, tit_pool *pool, const tit_format *format, bool is_wide);

/* A place on the chart of all colours, in millionths. */
typedef struct tit_point {
    int32_t x;
    int32_t y;
} tit_point;

/* The numbers of H.273 for what a header holds, or TIT_UNKNOWN_COLOUR. Null stands for the points of red and others. */
uint8_t tit_primaries_of(const tit_point *white, const tit_point rgb[3]);
uint8_t tit_transfer_of_gamma(uint32_t gamma);

#endif
