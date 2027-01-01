#ifndef TIT_READ_WEIGHTED_H
#define TIT_READ_WEIGHTED_H

#include "read_bits.h"
#include "read_guard.h"

/*
 * The weighted predictor: a mean of four guesses, each one weighted by how well it did nearby. Numbers are kept with
 * three more bits than samples have.
 */
enum {
    TIT_GUESSES = 4,
    TIT_WEIGHTED_BITS = 3,
};

/* 1 << TIT_INVERSE_BITS divided by 1, 2, 3 and so on. */
enum {
    TIT_INVERSES = 64,
    TIT_INVERSE_BITS = 24,
};
extern const uint32_t tit_weighted_inverses[TIT_INVERSES];

/* What the file may choose. */
typedef struct tit_weights {
    int32_t up_share; /* of the errors nearby in the second guess, in 32nds */
    int32_t left_share; /* in the third guess */
    int32_t mixed_shares[5]; /* in the fourth one */
    uint32_t most[TIT_GUESSES];
} tit_weights;

typedef struct tit_guess_errors {
    uint32_t size[TIT_GUESSES];
} tit_guess_errors;

/* Two rows of errors, and what was found out for the sample at hand. */
typedef struct tit_weighted {
    const tit_weights *weights;
    uint32_t width;
    tit_guess_errors *sizes[2]; /* of this row and of the one before */
    int32_t *errors[2]; /* of the whole prediction, with their signs */
    int64_t guesses[TIT_GUESSES];
    int64_t prediction;
} tit_weighted;

/* The samples around the one to be predicted. */
typedef struct tit_near {
    int64_t left;
    int64_t up;
    int64_t up_left;
    int64_t up_right;
    int64_t up_up;
    int64_t left_left;
    int64_t up_right_right;
} tit_near;

void tit_weights_read(tit_in *in, tit_weights *weights);

titellus_status tit_weighted_open(tit_guard *guard, const tit_weights *weights, uint32_t width, tit_weighted *w);
void tit_weighted_close(tit_guard *guard, tit_weighted *w);

void tit_weighted_next_row(tit_weighted *w);

/* Gives the prediction, and in error the largest error nearby. */
int64_t tit_weighted_predict(tit_weighted *w, uint32_t x, const tit_near *near, int32_t *error);

/* Has to follow each prediction, with the sample that it was for. */
void tit_weighted_learn(tit_weighted *w, uint32_t x, int32_t sample);

/* How much a guess counts that has made these errors nearby. */
static inline uint32_t tit_weight_for(uint32_t error, uint32_t most) {
    const uint32_t log = 63U - (uint32_t)__builtin_clzll((uint64_t)error + 1U);
    const uint32_t shift = (log > 5U) ? log - 5U : 0U;
    return 4U + ((most * tit_weighted_inverses[error >> shift]) >> shift);
}

#endif
