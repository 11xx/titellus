#ifndef TIT_CELLS_H
#define TIT_CELLS_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Cells are pixels, or how much a pixel differs from another, with 9 bits a channel and a sign. */

/* A pixel's first three channels, 9 bits apart. */
static inline uint32_t tit_spread_pixel(uint32_t pixel) {
    return (pixel & 0xFFU) | (pixel & 0xFF00U) << 1U | (pixel & 0xFF0000U) << 2U;
}

/* Each channel's difference in 9 bits with a sign. With the top bits set on one side, none borrows from the next. */
static inline uint32_t tit_spread_difference(uint32_t a, uint32_t b) {
    const uint32_t tops = 0x4020100U;
    return ((a | tops) - b) ^ tops;
}

/* Red and blue in each other's place. */
static inline uint32_t tit_swap_cell(uint32_t cell) {
    return (cell & 0x3FE00U) | (cell & 511U) << 18U | (cell >> 18U & 511U);
}

static inline int32_t tit_cell_channel(uint32_t cell, uint32_t channel) {
    return (int32_t)(cell << (23U - 9U * channel)) >> 23; /* all the way up, and back with the sign */
}

/*
 * What a change between neighbours takes when it is written, in sixteenths of a bit: 1.75 bits and its logarithm, which
 * is read off the exponent of a float and the first four bits behind it, or half a bit where there is no change.
 */
enum {
    TIT_PRICE_SHIFT = 19,
    TIT_PRICE_LESS = 127 * 16 - 28, /* what the bits of a float have too much then */
    TIT_PRICE_LEAST = 8,
};

static inline uint32_t tit_price_size(int32_t change) {
    const float size = (float)abs(change);
    uint32_t bits;
    memcpy(&bits, &size, sizeof bits);
    return (change == 0) ? (uint32_t)TIT_PRICE_LEAST : (bits >> TIT_PRICE_SHIFT) - (uint32_t)TIT_PRICE_LESS;
}

/* How far a channel is from what left and up less upper left would make it, kept between left and up. */
static inline int32_t tit_channel_change(uint32_t cell, uint32_t left, uint32_t up, uint32_t up_left, uint32_t c) {
    const int32_t l = tit_cell_channel(left, c);
    const int32_t u = tit_cell_channel(up, c);
    const int32_t sum = l + u - tit_cell_channel(up_left, c);
    const int32_t low = (l < u) ? l : u;
    const int32_t high = (l < u) ? u : l;
    const int32_t above_low = (sum < low) ? low : sum;
    return tit_cell_channel(cell, c) - ((above_low > high) ? high : above_low);
}

/* About what a pixel takes that is written as a change from its neighbours. */
static inline uint32_t tit_price_change(uint32_t cell, uint32_t left, uint32_t up, uint32_t up_left) {
    const int32_t red = tit_channel_change(cell, left, up, up_left, 0U);
    const int32_t green = tit_channel_change(cell, left, up, up_left, 1U);
    const int32_t blue = tit_channel_change(cell, left, up, up_left, 2U);
    return tit_price_size(green) + tit_price_size(red - green) + tit_price_size(blue - green);
}

#endif
