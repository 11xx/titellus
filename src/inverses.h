#ifndef TIT_INVERSES_H
#define TIT_INVERSES_H

#include <stdint.h>

/* The quotients that the weighted predictor multiplies by: 1 << TIT_INVERSE_BITS divided by 1 and up, rounded down. */
enum {
    TIT_INVERSES = 64,
    TIT_INVERSE_BITS = 24,
};
extern const uint32_t tit_weighted_inverses[TIT_INVERSES];

#endif
