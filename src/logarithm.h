#ifndef TIT_LOGARITHM_H
#define TIT_LOGARITHM_H

#include <stdint.h>
#include <string.h>

/* The logarithm to the base 2 of a number that is not 0, to about three digits; the same on every machine. */
static inline float tit_log2(uint32_t v) {
    const float f = (float)v;
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    const uint32_t one = 127U << 23U;
    const uint32_t fraction = (bits & ((1U << 23U) - 1U)) | one;
    float x;
    memcpy(&x, &fraction, sizeof x);
    x -= 1.0F;
    return ((float)(bits >> 23U) - 127.0F) + x * (1.438073F + x * (-0.674767F + x * (0.317001F + x * -0.080307F)));
}

#endif
