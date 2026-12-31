#ifndef TIT_LEARNED_SAMPLES_H
#define TIT_LEARNED_SAMPLES_H

#include "entropy.h"

/*
 * What a tree can be learned from: for every sample of some planes, what each predictor leaves of it, and the answer to
 * each question that the tree may ask, as the number of cuts that lie below the property.
 */
enum {
    TIT_LEARNED_PREDICTORS = 6, /* the first of the format's; the weighted one takes readers long */
    TIT_LEARNED_PROPERTIES = 20, /* of the format's, from the first one on */
    TIT_LEARNED_CUTS = 31, /* of a property, at most */
    TIT_LEARNED_TOKENS = 48,
};

/* Prices numbers. 65,535 is the largest one. */
static const tit_uint_config tit_learned_config = {.split = 4, .msb = 1, .lsb = 0};

static inline uint32_t tit_learned_extra_bits(uint32_t token) {
    const uint32_t whole = 1U << tit_learned_config.split;
    return (token < whole) ? 0U : tit_learned_config.split - 1U + (token - whole) / 2U;
}

typedef struct tit_learned_plane {
    int32_t *samples;
    uint32_t width;
    uint32_t height;
    bool is_palette; /* which no plane is compared with; the others are all of one size */
} tit_learned_plane;

typedef struct tit_learned_samples {
    uint32_t count;
    uint16_t *numbers; /* those of the first predictor first; signs are folded in */
    uint8_t *tokens; /* of these numbers */
    uint8_t *steps; /* those of the first property first */
    int32_t cuts[TIT_LEARNED_PROPERTIES][TIT_LEARNED_CUTS]; /* from the least one up */
    uint8_t cut_counts[TIT_LEARNED_PROPERTIES];
} tit_learned_samples;

/* The planes of one stream in their order. False when memory runs out; close the samples all the same. */
bool tit_learned_collect(tit_learned_samples *s, const tit_learned_plane *planes, uint32_t count);
void tit_learned_close(tit_learned_samples *s);

#endif
