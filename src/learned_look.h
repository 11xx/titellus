#ifndef TIT_LEARNED_LOOK_H
#define TIT_LEARNED_LOOK_H

#include <string.h>

#include "learned_samples.h"
#include "memory.h"

/* What a row looks like to a learned tree, for the files that take samples and walk trees. */
enum { TIT_LOOK_PADDING = 64 }; /* samples around a row, which may be looked at as well */

/* What can be said about a row: the values of properties, and what predictors say of its samples. */
struct tit_learned_look {
    uint32_t properties; /* a bit for each one that is wanted */
    uint32_t predictors;
    int16_t *here; /* the samples, with room around them for the format's stand-ins */
    int16_t *up;
    int16_t *up_up;
    int16_t *values[TIT_LEARNED_PROPERTIES];
    int16_t *guesses[TIT_LEARNED_PREDICTORS];
    int16_t *gradient; /* what it would say of the row at hand */
    void *memory;
};

/* False when memory runs out; what there is belongs to the caller all the same. */
static inline bool tit_open_look(tit_learned_look *l, uint32_t widest, uint32_t properties, uint32_t predictors) {
    enum { ROWS = 4 };
    const size_t stride = ((size_t)widest + 3U * TIT_LOOK_PADDING - 1U) / TIT_LOOK_PADDING * TIT_LOOK_PADDING;
    *l = (tit_learned_look){
        .properties = properties,
        .predictors = predictors,
        .memory = tit_new_zeroed((ROWS + TIT_LEARNED_PROPERTIES + TIT_LEARNED_PREDICTORS) * stride, sizeof(int16_t))};
    if (l->memory == NULL) {
        return false;
    }
    int16_t *at = (int16_t *)l->memory + TIT_LOOK_PADDING;
    int16_t **const rows[ROWS] = {&l->here, &l->up, &l->up_up, &l->gradient};
    for (uint32_t i = 0; i < ROWS; ++i, at += stride) {
        *rows[i] = at;
    }
    for (uint32_t i = 0; i < TIT_LEARNED_PROPERTIES; ++i, at += stride) {
        l->values[i] = at;
    }
    for (uint32_t i = 0; i < TIT_LEARNED_PREDICTORS; ++i, at += stride) {
        l->guesses[i] = at;
    }
    return true;
}

static inline int16_t tit_size_of(int16_t v) {
    return (int16_t)((v < 0) ? -v : v);
}

static inline int16_t tit_gradient_of(int16_t left, int16_t up, int16_t up_left) {
    const int16_t low = (left < up) ? left : up;
    const int16_t high = (left < up) ? up : left;
    const int16_t sum = (int16_t)(left + up - up_left);
    const int16_t above = (sum > low) ? sum : low;
    return (above < high) ? above : high;
}

/* Where the samples around those of a row stand. */
typedef struct tit_around {
    const int16_t *left;
    const int16_t *up;
    const int16_t *up_left;
    const int16_t *up_right;
    const int16_t *up_up;
} tit_around;

static inline __attribute__((always_inline)) tit_around tit_look_around(tit_learned_look *l, const tit_learned_plane *p,
                                                                        uint32_t y) {
    const uint32_t width = p->width;
    const int16_t *row = p->samples + (size_t)y * width;
    memcpy(l->here, row, width * sizeof *row);
    if (y == 0U) {
        const int16_t *left = l->here - 1;
        l->here[-1] = 0;
        return (tit_around){left, left, left, left, left};
    }
    memcpy(l->up, row - width, width * sizeof *row);
    l->here[-1] = l->up[0];
    l->up[-1] = l->up[0];
    l->up[width] = l->up[width - 1U];
    memcpy(l->up_up, (y > 1U) ? row - 2U * (size_t)width : l->up, width * sizeof *row);
    return (tit_around){l->here - 1, l->up, l->up - 1, l->up + 1, l->up_up};
}

/* For a property that is wanted, fills in its values. */
#define TIT_FILL(property, value)                                                                                      \
    if ((l->properties >> (property) & 1U) != 0U) {                                                                    \
        int16_t *restrict to = l->values[property];                                                                    \
        for (uint32_t x = 0; x < width; ++x) {                                                                         \
            to[x] = (int16_t)(value);                                                                                  \
        }                                                                                                              \
    }

#define TIT_GUESS(predictor, value)                                                                                    \
    if ((l->predictors >> (predictor) & 1U) != 0U) {                                                                   \
        int16_t *restrict to = l->guesses[predictor];                                                                  \
        for (uint32_t x = 0; x < width; ++x) {                                                                         \
            to[x] = (int16_t)(value);                                                                                  \
        }                                                                                                              \
    }

static inline
    __attribute__((always_inline)) void tit_look_at_row(tit_learned_look *l, const tit_learned_plane *p, uint32_t y) {
    const uint32_t width = p->width;
    if ((l->properties >> TIT_BEFORE & 15U) != 0U) {
        if (p->has_before) {
            const tit_around b = tit_look_around(l, p - 1, y);
            for (uint32_t x = 0; x < width; ++x) {
                l->gradient[x] = (int16_t)(l->here[x] - tit_gradient_of(b.left[x], b.up[x], b.up_left[x]));
            }
        } else {
            memset(l->here, 0, width * sizeof *l->here);
            memset(l->gradient, 0, width * sizeof *l->gradient);
        }
        TIT_FILL(TIT_BEFORE, tit_size_of(l->here[x]))
        TIT_FILL(TIT_BEFORE + 1, l->here[x])
        TIT_FILL(TIT_BEFORE + 2, tit_size_of(l->gradient[x]))
        TIT_FILL(TIT_BEFORE + 3, l->gradient[x])
    }
    const tit_around a = tit_look_around(l, p, y);
    for (uint32_t x = 0; x < width; ++x) {
        l->gradient[x] = (int16_t)(a.left[x] + a.up[x] - a.up_left[x]);
    }
    l->gradient[-1] = 0;
    TIT_FILL(TIT_CHANNEL, p->channel)
    TIT_FILL(TIT_ROW, y)
    TIT_FILL(TIT_COLUMN, x)
    TIT_FILL(TIT_UP_SIZE, tit_size_of(a.up[x]))
    TIT_FILL(TIT_LEFT_SIZE, tit_size_of(a.left[x]))
    TIT_FILL(TIT_UP, a.up[x])
    TIT_FILL(TIT_LEFT, a.left[x])
    TIT_FILL(TIT_LEFT_LESS_GUESS, a.left[x] - l->gradient[(ptrdiff_t)x - 1])
    TIT_FILL(TIT_GRADIENT, l->gradient[x])
    TIT_FILL(TIT_LEFT_SLOPE, a.left[x] - a.up_left[x])
    TIT_FILL(TIT_UP_SLOPE, a.up_left[x] - a.up[x])
    TIT_FILL(TIT_RIGHT_SLOPE, a.up[x] - a.up_right[x])
    TIT_FILL(TIT_UPPER_SLOPE, a.up[x] - a.up_up[x])
    TIT_FILL(TIT_OUTER_SLOPE, a.left[x] - a.left[(ptrdiff_t)x - 1])
    l->values[TIT_OUTER_SLOPE][0] = 0;
    l->values[TIT_OUTER_SLOPE][1] = 0;
    TIT_GUESS(TIT_PREDICT_ZERO, 0)
    TIT_GUESS(TIT_PREDICT_LEFT, a.left[x])
    TIT_GUESS(TIT_PREDICT_UP, a.up[x])
    TIT_GUESS(TIT_PREDICT_MEAN, (a.left[x] + a.up[x]) / 2)
    TIT_GUESS(TIT_PREDICT_SELECT,
              (tit_size_of((int16_t)(a.up[x] - a.up_left[x])) < tit_size_of((int16_t)(a.left[x] - a.up_left[x])))
                  ? a.left[x]
                  : a.up[x])
    TIT_GUESS(TIT_PREDICT_GRADIENT, tit_gradient_of(a.left[x], a.up[x], a.up_left[x]))
}

#undef TIT_FILL
#undef TIT_GUESS

#endif
