#include "follow_choose.h"

#include "block_mask.h"
#include "follow.h"
#include "memory.h"

enum {
    MOST_FACTOR = 127,
    TILE_BLOCKS = TIJ_TILE_BLOCKS * TIJ_TILE_BLOCKS,
    SET_COST = 3, /* of a coefficient that is not zero, */
    WIDTH_COST = 2, /* and of each bit that its size has */
    FACTOR_COST = 24, /* of a factor that is not 0 */
    REFUSED = 1 << 19, /* more than a tile can cost, for a coefficient that no JPEG has */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

/* The blocks of a tile in which luma has more than its lowest frequency. */
typedef struct tile {
    const int16_t *luma[TILE_BLOCKS];
    int16_t *chroma[TILE_BLOCKS];
    uint32_t ends[TILE_BLOCKS]; /* behind the last coefficient of luma, in steps of 8 */
    uint32_t count;
} tile;

typedef struct factor_steps {
    int32_t of[TIJ_COEFFICIENTS];
} factor_steps;

static void make_steps(const int32_t *ratios, int32_t factor, factor_steps *steps) {
    const int32_t scale = tij_follow_scale(factor);
    steps->of[0] = 0;
    for (uint32_t i = 1; i < TIJ_COEFFICIENTS; ++i) {
        steps->of[i] = (int32_t)tij_follow_step(ratios[i], scale);
    }
}

/* About how many bits chroma takes behind these steps, where luma is not zero. */
static ALWAYS_INLINE uint32_t sum_costs(const tile *t, const factor_steps *steps) {
    uint32_t total = 0;
    for (uint32_t b = 0; b < t->count; ++b) {
        const int16_t *luma = t->luma[b];
        const int16_t *chroma = t->chroma[b];
        for (uint32_t i = 0; i < t->ends[b]; i += 8U) {
            for (uint32_t k = i; k < i + 8U; ++k) {
                const int32_t guess = (luma[k] * steps->of[k] + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
                const int32_t rest = chroma[k] - guess;
                const int32_t absolute = (rest < 0) ? -rest : rest;
                const float size = (float)absolute + 0.5F;
                uint32_t bits;
                memcpy(&bits, &size, sizeof bits);
                total += ((bits >> 23U) - 126U) * WIDTH_COST + ((rest != 0) ? SET_COST : 0U) +
                         ((absolute > TIJ_MOST_VALUE) ? REFUSED : 0U);
            }
        }
    }
    return total;
}

static ALWAYS_INLINE void take_away(const tile *t, const factor_steps *steps) {
    for (uint32_t b = 0; b < t->count; ++b) {
        const int16_t *luma = t->luma[b];
        int16_t *chroma = t->chroma[b];
        for (uint32_t i = 0; i < t->ends[b]; i += 8U) {
            for (uint32_t k = i; k < i + 8U; ++k) {
                const int32_t guess = (luma[k] * steps->of[k] + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
                chroma[k] = (int16_t)(chroma[k] - guess);
            }
        }
    }
}

/* Sums up what the factor with the least squares is made of. */
static ALWAYS_INLINE void sum_products(const tile *t, const int32_t *ratios, int64_t *mixed, int64_t *squares) {
    int64_t xy = 0;
    int64_t yy = 0;
    for (uint32_t b = 0; b < t->count; ++b) {
        const int16_t *luma = t->luma[b];
        const int16_t *chroma = t->chroma[b];
        for (uint32_t i = 0; i < t->ends[b]; i += 8U) {
            for (uint32_t k = (i == 0U) ? 1U : i; k < i + 8U; ++k) {
                const int64_t y = ((int64_t)luma[k] * ratios[k]) >> 4;
                xy += y * chroma[k];
                yy += y * y >> (TIJ_FACTOR_BITS - 4);
            }
        }
    }
    *mixed = xy;
    *squares = yy;
}

#if TIT_X86
TIT_AVX2 static uint32_t sum_costs_avx2(const tile *t, const factor_steps *steps) {
    return sum_costs(t, steps);
}

TIT_AVX2 static void take_away_avx2(const tile *t, const factor_steps *steps) {
    take_away(t, steps);
}

TIT_AVX2 static void sum_products_avx2(const tile *t, const int32_t *ratios, int64_t *mixed, int64_t *squares) {
    sum_products(t, ratios, mixed, squares);
}
#endif

static uint32_t cost_of(const tile *t, const int32_t *ratios, int32_t factor, factor_steps *steps) {
    make_steps(ratios, factor, steps);
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return sum_costs_avx2(t, steps);
    }
#endif
    return sum_costs(t, steps);
}

/* The factor with the least squares. */
static int32_t fit(const tile *t, const int32_t *ratios) {
    int64_t mixed;
    int64_t squares;
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        sum_products_avx2(t, ratios, &mixed, &squares);
    } else {
        sum_products(t, ratios, &mixed, &squares);
    }
#else
    sum_products(t, ratios, &mixed, &squares);
#endif
    if (squares <= 0) {
        return 0;
    }
    const int64_t doubled = mixed * 2 * TIJ_FACTOR_UNITS / squares;
    const int64_t factor = (doubled + ((doubled < 0) ? -1 : 1)) / 2;
    return (int32_t)((factor > MOST_FACTOR) ? MOST_FACTOR : (factor < -MOST_FACTOR) ? -MOST_FACTOR : factor);
}

/* Goes from the factor with the least squares downhill, and falls back to none. */
static int32_t choose(const tile *t, const int32_t *ratios) {
    factor_steps steps;
    const uint32_t without = cost_of(t, ratios, 0, &steps);
    int32_t best = fit(t, ratios);
    if (best == 0 || without == 0U) {
        return 0;
    }
    uint32_t least = cost_of(t, ratios, best, &steps);
    for (int32_t step = 4; step > 0; step /= 2) {
        for (int32_t way = -1; way <= 1; way += 2) {
            const int32_t next = best + way * step;
            if (next < -MOST_FACTOR || next > MOST_FACTOR) {
                continue;
            }
            const uint32_t cost = cost_of(t, ratios, next, &steps);
            if (cost < least) {
                least = cost;
                best = next;
                break;
            }
        }
    }
    return (least + FACTOR_COST < without) ? best : 0;
}

typedef struct follow_work {
    const tij_channels *channels;
    tij_component *const *components;
    const tij_factors *factors;
    int32_t ratios[TIJ_CHANNELS][TIJ_COEFFICIENTS];
} follow_work;

static void open_tile(const follow_work *w, uint32_t c, uint32_t x, uint32_t y, tile *t) {
    const tij_channels *ch = w->channels;
    t->count = 0;
    for (uint32_t v = y * TIJ_TILE_BLOCKS; v < (y + 1U) * TIJ_TILE_BLOCKS && v < ch->rows; ++v) {
        for (uint32_t h = x * TIJ_TILE_BLOCKS; h < (x + 1U) * TIJ_TILE_BLOCKS && h < ch->columns; ++h) {
            const size_t at = ((size_t)v * ch->columns + h) * TIJ_COEFFICIENTS;
            const uint64_t mask = tij_block_mask(ch->components[1]->blocks + at) & ~UINT64_C(1);
            if (mask != 0U) {
                t->luma[t->count] = ch->components[1]->blocks + at;
                t->chroma[t->count] = w->components[c]->blocks + at;
                t->ends[t->count++] = (71U - (uint32_t)__builtin_clzll(mask)) & ~7U;
            }
        }
    }
}

static void follow_row(void *context, uint32_t worker, uint32_t index) {
    const follow_work *w = context;
    (void)worker;
    for (uint32_t x = 0; x < w->factors->columns; ++x) {
        for (uint32_t c = 0; c < TIJ_CHANNELS; c += 2U) {
            tile t;
            open_tile(w, c, x, index, &t);
            const int32_t factor = choose(&t, w->ratios[c]);
            w->factors->of[c][(size_t)index * w->factors->columns + x] = (int8_t)factor;
            if (factor != 0) {
                factor_steps steps;
                make_steps(w->ratios[c], factor, &steps);
#if TIT_X86
                if (tit_cpu_has_avx2()) {
                    take_away_avx2(&t, &steps);
                    continue;
                }
#endif
                take_away(&t, &steps);
            }
        }
    }
}

bool tij_factors_choose(tit_pool *pool, const tij_channels *ch, tij_component *const components[TIJ_CHANNELS],
                        tij_factors *factors) {
    *factors = (tij_factors){
        .columns = tij_divide_up(ch->columns, TIJ_TILE_BLOCKS),
        .rows = tij_divide_up(ch->rows, TIJ_TILE_BLOCKS),
    };
    follow_work w = {.channels = ch, .components = components, .factors = factors};
    for (uint32_t c = 0; c < TIJ_CHANNELS; c += 2U) {
        if (components[c] == NULL || ch->shifts.x[c] != 0U || ch->shifts.y[c] != 0U || ch->shifts.x[1] != 0U ||
            ch->shifts.y[1] != 0U) {
            return true;
        }
        tij_follow_ratios(ch->quants[1], ch->quants[c], w.ratios[c]);
        for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
            if (w.ratios[c][i] > 16 << TIJ_FACTOR_BITS) {
                return true; /* too far apart to follow, and for the arithmetic */
            }
        }
    }
    for (uint32_t c = 0; c < TIJ_CHANNELS; c += 2U) {
        factors->of[c] = tit_new_zeroed(factors->columns, factors->rows);
        if (factors->of[c] == NULL) {
            return false;
        }
    }
    tit_pool_run(pool, factors->rows, follow_row, &w);
    return true;
}
