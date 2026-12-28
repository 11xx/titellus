#include "read_weighted.h"

enum {
    SCALE = 1 << TIT_WEIGHTED_BITS,
    ROUND = SCALE / 2 - 1,
    INVERSES = 64,
    INVERSE_BITS = 24,
};

/* 1 << INVERSE_BITS divided by 1, 2, 3 and so on. */
static const uint32_t inverses[INVERSES] = {
    16777216, 8388608, 5592405, 4194304, 3355443, 2796202, 2396745, 2097152, 1864135, 1677721, 1525201,
    1398101,  1290555, 1198372, 1118481, 1048576, 986895,  932067,  883011,  838860,  798915,  762600,
    729444,   699050,  671088,  645277,  621378,  599186,  578524,  559240,  541200,  524288,  508400,
    493447,   479349,  466033,  453438,  441505,  430185,  419430,  409200,  399457,  390167,  381300,
    372827,   364722,  356962,  349525,  342392,  335544,  328965,  322638,  316551,  310689,  305040,
    299593,   294337,  289262,  284359,  279620,  275036,  270600,  266305,  262144,
};

void tit_weights_read(tit_in *in, tit_weights *weights) {
    *weights = (tit_weights){
        .up_share = 16,
        .left_share = 10,
        .mixed_shares = {7, 7, 7, 0, 0},
        .most = {13U, 12U, 12U, 12U},
    };
    if (tit_in_flag(in)) {
        return;
    }
    weights->up_share = (int32_t)tit_in_read(in, 5U);
    weights->left_share = (int32_t)tit_in_read(in, 5U);
    for (uint32_t i = 0; i < 5U; ++i) {
        weights->mixed_shares[i] = (int32_t)tit_in_read(in, 5U);
    }
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        weights->most[i] = tit_in_read(in, 4U);
    }
}

titellus_status tit_weighted_open(tit_guard *guard, const tit_weights *weights, uint32_t width, tit_weighted *w) {
    *w = (tit_weighted){.weights = weights, .width = width};
    for (uint32_t i = 0; i < 2U; ++i) {
        w->sizes[i] = tit_guard_calloc(guard, width, sizeof *w->sizes[i]);
        w->errors[i] = tit_guard_calloc(guard, width, sizeof *w->errors[i]);
    }
    if (w->sizes[0] == NULL || w->sizes[1] == NULL || w->errors[0] == NULL || w->errors[1] == NULL) {
        tit_weighted_close(guard, w);
        return tit_guard_status(guard);
    }
    return TITELLUS_OK;
}

void tit_weighted_close(tit_guard *guard, tit_weighted *w) {
    for (uint32_t i = 0; i < 2U; ++i) {
        tit_guard_free(guard, w->sizes[i]);
        tit_guard_free(guard, w->errors[i]);
    }
    *w = (tit_weighted){0};
}

void tit_weighted_next_row(tit_weighted *w) {
    tit_guess_errors *sizes = w->sizes[0];
    int32_t *errors = w->errors[0];
    w->sizes[0] = w->sizes[1];
    w->sizes[1] = sizes;
    w->errors[0] = w->errors[1];
    w->errors[1] = errors;
}

/* The errors of a guess around x: up, up left, up right, left and the one before it. The edges count some twice. */
static uint32_t error_sum(const tit_weighted *w, uint32_t x, uint32_t guess) {
    const tit_guess_errors *up = w->sizes[1];
    const tit_guess_errors *here = w->sizes[0];
    const uint32_t left = (x > 0U) ? here[x - 1U].size[guess] : 0U;
    const uint32_t above = up[x].size[guess] + left;
    const uint32_t right = (x + 1U < w->width) ? up[x + 1U].size[guess] : above;
    uint32_t before = above;
    if (x > 0U) {
        before = up[x - 1U].size[guess] + ((x > 1U) ? here[x - 2U].size[guess] : 0U);
    }
    return above + right + before;
}

static uint32_t weight_for(uint32_t error, uint32_t most) {
    const uint32_t log = 63U - (uint32_t)__builtin_clzll((uint64_t)error + 1U);
    const uint32_t shift = (log > 5U) ? log - 5U : 0U;
    return 4U + ((most * inverses[error >> shift]) >> shift);
}

static int64_t weighted_mean(const int64_t *guesses, uint32_t *weights) {
    uint32_t sum = weights[0] + weights[1] + weights[2] + weights[3];
    const uint32_t shift = 31U - (uint32_t)__builtin_clz(sum) - 4U;
    sum = 0;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        weights[i] >>= shift;
        sum += weights[i];
    }
    int64_t total = (int64_t)(sum >> 1U) - 1;
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        total += guesses[i] * weights[i];
    }
    return (int64_t)((uint64_t)total * inverses[sum - 1U]) >> INVERSE_BITS;
}

static int64_t larger_size(int64_t a, int64_t b) {
    return (((b < 0) ? -b : b) > ((a < 0) ? -a : a)) ? b : a;
}

int64_t tit_weighted_predict(tit_weighted *w, uint32_t x, const tit_near *near, int32_t *error) {
    const tit_weights *c = w->weights;
    const int64_t up = near->up * SCALE;
    const int64_t left = near->left * SCALE;
    const int64_t up_right = near->up_right * SCALE;
    const int64_t up_left = near->up_left * SCALE;
    const int64_t up_up = near->up_up * SCALE;
    const int64_t error_left = (x > 0U) ? w->errors[0][x - 1U] : 0;
    const int64_t error_up = w->errors[1][x];
    const int64_t error_up_left = w->errors[1][(x > 0U) ? x - 1U : x];
    const int64_t error_up_right = w->errors[1][(x + 1U < w->width) ? x + 1U : x];
    *error = (int32_t)larger_size(larger_size(larger_size(error_left, error_up), error_up_left), error_up_right);

    const int64_t both = error_up + error_left;
    w->guesses[0] = left + up_right - up;
    w->guesses[1] = up - (((both + error_up_right) * c->up_share) >> 5);
    w->guesses[2] = left - (((both + error_up_left) * c->left_share) >> 5);
    w->guesses[3] = up - ((error_up_left * c->mixed_shares[0] + error_up * c->mixed_shares[1] +
                           error_up_right * c->mixed_shares[2] + (up_up - up) * c->mixed_shares[3] +
                           (up_left - left) * c->mixed_shares[4]) >>
                          5);
    uint32_t weights[TIT_GUESSES];
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        weights[i] = weight_for(error_sum(w, x, i), c->most[i]);
    }
    int64_t mean = weighted_mean(w->guesses, weights);
    if (((error_up ^ error_left) | (error_up ^ error_up_left)) <= 0) { /* errors of both signs, or all the same */
        const int64_t low = (left < up) ? left : up;
        const int64_t high = (left < up) ? up : left;
        const int64_t least = (up_right < low) ? up_right : low;
        const int64_t largest = (up_right > high) ? up_right : high;
        mean = (mean > largest) ? largest : mean;
        mean = (mean < least) ? least : mean;
    }
    w->prediction = mean;
    return (mean + ROUND) >> TIT_WEIGHTED_BITS;
}

void tit_weighted_learn(tit_weighted *w, uint32_t x, int32_t sample) {
    const int64_t exact = (int64_t)sample * SCALE;
    w->errors[0][x] = (int32_t)(w->prediction - exact);
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        const int64_t off = w->guesses[i] - exact;
        w->sizes[0][x].size[i] = (uint32_t)((((off < 0) ? -off : off) + ROUND) >> TIT_WEIGHTED_BITS);
    }
}
