#include "follow_choose.h"

#include "block_mask.h"
#include "follow.h"
#include "memory.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    MOST_FACTOR = 127,
    TILE_BLOCKS = TIJ_TILE_BLOCKS * TIJ_TILE_BLOCKS,
    SET_COST = 3, /* of a coefficient that is not zero, */
    WIDTH_COST = 2, /* and of each bit that its size has */
    FACTOR_COST = 24, /* of a factor that is not 0 */
    SHORT_BITS = 12, /* of fraction in short ratios */
    MOST_SHORT = 1 << 14,
    NARROW_STEP = 1 << 14,
    REFUSED = 1 << 19, /* more than a tile can cost, for a coefficient that no JPEG has */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

/* The blocks of a tile in which luma has more than its lowest frequency. */
typedef struct tile {
    const int16_t *luma[TILE_BLOCKS];
    int16_t *chroma[TILE_BLOCKS];
    uint32_t ends[TILE_BLOCKS]; /* behind the last coefficient of luma, in steps of 32 */
    uint32_t count;
} tile;

typedef struct factor_steps {
    int32_t of[TIJ_COEFFICIENTS];
    int16_t narrow[TIJ_COEFFICIENTS]; /* the same, if is_narrow says that they fit with room to spare */
    bool is_narrow;
} factor_steps;

static void make_steps(const int32_t *ratios, int32_t factor, factor_steps *steps) {
    const int32_t scale = tij_follow_scale(factor);
    int32_t wide = 0;
    steps->of[0] = 0;
    steps->narrow[0] = 0;
    for (uint32_t i = 1; i < TIJ_COEFFICIENTS; ++i) {
        const int32_t step = (int32_t)tij_follow_step(ratios[i], scale);
        steps->of[i] = step;
        steps->narrow[i] = (int16_t)step;
        wide |= (step < 0) ? -step : step;
    }
    steps->is_narrow = wide < NARROW_STEP;
}

/*
 * About how many bits chroma takes behind these steps, where luma is not zero: SET_COST for a coefficient that is not
 * zero, and WIDTH_COST for each bit that its size has, up to eight.
 */
static uint32_t sum_costs(const tile *t, const factor_steps *steps) {
    uint32_t total = 0;
    int32_t refused = 0;
    for (uint32_t b = 0; b < t->count; ++b) {
        const int16_t *luma = t->luma[b];
        const int16_t *chroma = t->chroma[b];
        for (uint32_t k = 0; k < t->ends[b]; ++k) {
            const int32_t guess = (luma[k] * steps->of[k] + (1 << (TIJ_FACTOR_BITS - 1))) >> TIJ_FACTOR_BITS;
            const int32_t rest = chroma[k] - guess;
            const int32_t a = (rest < 0) ? -rest : rest;
            const int32_t bits = (a > 0) + (a > 1) + (a > 3) + (a > 7) + (a > 15) + (a > 31) + (a > 63) + (a > 127);
            total += (uint32_t)(bits * WIDTH_COST + (a > 0) * SET_COST);
            refused |= (a > TIJ_MOST_VALUE);
        }
    }
    return total + (uint32_t)(refused * REFUSED);
}

#if TIT_VECTORS
/* The same for narrow steps. */
TIT_AVX2 static uint32_t sum_costs_avx2(const tile *t, const factor_steps *steps) {
    const __m256i low_costs = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 5, 7, 7, 9, 9, 9, 9, 11, 11, 11, 11, 11, 11, 11, 11)); /* of sizes below 16, */
    const __m256i high_costs = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 13, 15, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 19, 19, 19)); /* and of sixteenths of others */
    const __m256i nibble = _mm256_set1_epi8(15);
    __m256i total = _mm256_setzero_si256();
    __m256i most = _mm256_setzero_si256();
    for (uint32_t b = 0; b < t->count; ++b) {
        for (uint32_t i = 0; i < t->ends[b]; i += 32U) {
            __m256i sizes[2];
            for (uint32_t k = 0; k < 2U; ++k) {
                const size_t at = i + (size_t)k * 16U;
                const __m256i luma = _mm256_loadu_si256((const __m256i *)(const void *)(t->luma[b] + at));
                const __m256i chroma = _mm256_loadu_si256((const __m256i *)(const void *)(t->chroma[b] + at));
                const __m256i step = _mm256_loadu_si256((const __m256i *)(const void *)(steps->narrow + at));
                const __m256i guess = _mm256_mulhrs_epi16(_mm256_slli_epi16(luma, 15 - TIJ_FACTOR_BITS), step);
                sizes[k] = _mm256_abs_epi16(_mm256_sub_epi16(chroma, guess));
                most = _mm256_max_epi16(most, sizes[k]);
            }
            const __m256i bytes = _mm256_packus_epi16(sizes[0], sizes[1]);
            const __m256i low = _mm256_shuffle_epi8(low_costs, _mm256_and_si256(bytes, nibble));
            const __m256i high = _mm256_shuffle_epi8(high_costs, _mm256_and_si256(_mm256_srli_epi16(bytes, 4), nibble));
            total = _mm256_add_epi64(total, _mm256_sad_epu8(_mm256_max_epu8(low, high), _mm256_setzero_si256()));
        }
    }
    const __m256i refused = _mm256_cmpgt_epi16(most, _mm256_set1_epi16(TIJ_MOST_VALUE));
    const __m128i sums = _mm_add_epi64(_mm256_castsi256_si128(total), _mm256_extracti128_si256(total, 1));
    const uint32_t sum = (uint32_t)(_mm_cvtsi128_si32(sums) + _mm_extract_epi32(sums, 2));
    return sum + ((_mm256_testz_si256(refused, refused) != 0) ? 0U : (uint32_t)REFUSED);
}
#endif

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

/* Half the ratios, doubled this often: as large as they can be while what luma makes of them stays below 2^13. */
typedef struct short_ratios {
    int16_t of[TIJ_COEFFICIENTS];
    uint32_t doublings;
} short_ratios;

/* Sums up what the factor with the least squares is made of. */
static ALWAYS_INLINE void sum_products(const tile *t, const short_ratios *ratios, int64_t *mixed, int64_t *squares) {
    int64_t xy = 0;
    int64_t yy = 0;
    for (uint32_t b = 0; b < t->count; ++b) {
        const int16_t *luma = t->luma[b];
        const int16_t *chroma = t->chroma[b];
        for (uint32_t i = 0; i < t->ends[b]; i += 8U) {
            int32_t some_xy = 0; /* each product is below 2^27 */
            int32_t some_yy = 0;
            for (uint32_t k = i; k < i + 8U; ++k) {
                const int16_t y = (int16_t)((luma[k] * ratios->of[k] + (1 << (SHORT_BITS - 1))) >> SHORT_BITS);
                some_xy += y * chroma[k];
                some_yy += y * y;
            }
            xy += some_xy;
            yy += some_yy;
        }
    }
    *mixed = xy;
    *squares = yy;
}

#if TIT_VECTORS
TIT_AVX2 static void take_away_avx2(const tile *t, const factor_steps *steps) {
    take_away(t, steps);
}

TIT_AVX2 static void sum_products_avx2(const tile *t, const short_ratios *ratios, int64_t *mixed, int64_t *squares) {
    sum_products(t, ratios, mixed, squares);
}
#endif

static uint32_t cost_of(const tile *t, const int32_t *ratios, int32_t factor, factor_steps *steps) {
    make_steps(ratios, factor, steps);
#if TIT_VECTORS
    if (steps->is_narrow && tit_cpu_has_vectors()) {
        return sum_costs_avx2(t, steps);
    }
#endif
    return sum_costs(t, steps);
}

/* The factor with the least squares. */
static int32_t fit(const tile *t, const short_ratios *ratios) {
    int64_t mixed;
    int64_t squares;
#if TIT_VECTORS
    if (tit_cpu_has_vectors()) {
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
    const int64_t doubled = mixed * (TIJ_FACTOR_UNITS / 2 << ratios->doublings) / squares;
    const int64_t factor = (doubled + ((doubled < 0) ? -1 : 1)) / 2;
    return (int32_t)((factor > MOST_FACTOR) ? MOST_FACTOR : (factor < -MOST_FACTOR) ? -MOST_FACTOR : factor);
}

/* Goes from the factor with the least squares downhill, and falls back to none. */
static int32_t choose(const tile *t, const int32_t *ratios, const short_ratios *shorts) {
    factor_steps steps;
    const uint32_t without = cost_of(t, ratios, 0, &steps);
    int32_t best = fit(t, shorts);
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
    short_ratios shorts[TIJ_CHANNELS];
} follow_work;

/* False when they are too far apart to follow, and for the arithmetic. */
static bool shorten(const int32_t *ratios, short_ratios *shorts) {
    enum { MOST_DOUBLINGS = 8 };
    int32_t most = 0;
    for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
        most = (ratios[i] > most) ? ratios[i] : most;
    }
    if (most > 2 * MOST_SHORT) {
        return false;
    }
    shorts->doublings = 0;
    while (shorts->doublings < MOST_DOUBLINGS && most << (shorts->doublings + 1U) <= 2 * MOST_SHORT) {
        shorts->doublings += 1U;
    }
    for (uint32_t i = 0; i < TIJ_COEFFICIENTS; ++i) {
        shorts->of[i] = (int16_t)((i == 0U) ? 0 : ratios[i] << shorts->doublings >> 1U);
    }
    return true;
}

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
                t->ends[t->count++] = (mask >> 32U != 0U) ? 64U : 32U;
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
            const int32_t factor = choose(&t, w->ratios[c], &w->shorts[c]);
            w->factors->of[c][(size_t)index * w->factors->columns + x] = (int8_t)factor;
            if (factor != 0) {
                factor_steps steps;
                make_steps(w->ratios[c], factor, &steps);
#if TIT_VECTORS
                if (tit_cpu_has_vectors()) {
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
        if (!shorten(w.ratios[c], &w.shorts[c])) {
            return true;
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
