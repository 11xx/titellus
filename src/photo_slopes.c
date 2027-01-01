#include "photo_slopes.h"

#include <stdlib.h>

#include "cpu.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

#define ALWAYS_INLINE inline __attribute__((always_inline))

enum {
    LANES = 8,
    SEEN_WEIGHT = 6, /* beside which a token that was not seen counts 1; more makes codes that are hardly worth it */
    NO_LIMIT = INT32_MAX,
};

/* The samples around the next one, with the stand-ins that the format prescribes at the edges. */
typedef struct near {
    int32_t left;
    int32_t up;
    int32_t up_left;
    int32_t up_right;
    int32_t left_left;
    int32_t up_up;
    int32_t up_right_right;
} near;

static near near_at(const tit_slope_rows *r, uint32_t x) {
    near n;
    n.left = (x > 0U) ? r->at[x - 1U] : (r->up != NULL) ? r->up[0] : 0;
    n.up = (r->up != NULL) ? r->up[x] : n.left;
    n.up_left = (x > 0U && r->up != NULL) ? r->up[x - 1U] : n.left;
    n.up_right = (x + 1U < r->width && r->up != NULL) ? r->up[x + 1U] : n.up;
    n.left_left = (x > 1U) ? r->at[x - 2U] : n.left;
    n.up_up = (r->up_up != NULL) ? r->up_up[x] : n.up;
    n.up_right_right = (x + 2U < r->width && r->up != NULL) ? r->up[x + 2U] : n.up_right;
    return n;
}

static int32_t inner_size(const near *n) {
    const int32_t across = abs(n->left - n->up_left);
    const int32_t down = abs(n->up_left - n->up);
    return (across > down) ? across : down;
}

static int32_t outer_size(const near *n) {
    return abs(n->up - n->up_right);
}

static int32_t gradient_of(const near *n) {
    const int32_t low = (n->left < n->up) ? n->left : n->up;
    const int32_t high = (n->left < n->up) ? n->up : n->left;
    const int32_t v = n->left + n->up - n->up_left;
    return (v < low) ? low : (v > high) ? high : v;
}

static int32_t mean_of(const near *n) {
    return (6 * n->up - 2 * n->up_up + 7 * n->left + n->left_left + n->up_right_right + 3 * n->up_right + 8) / 16;
}

static uint32_t cell_of(const tit_slope_plan *p, const near *n) {
    const int32_t inner = inner_size(n);
    const int32_t outer = outer_size(n);
    uint32_t cell = 0;
    for (uint32_t i = 0; i < TIT_SLOPE_INNER - 1; ++i) {
        cell += (inner > p->inner[i]) ? (uint32_t)TIT_SLOPE_OUTER : 0U;
    }
    for (uint32_t i = 0; i < TIT_SLOPE_OUTER - 1; ++i) {
        cell += (outer > p->outer[i]) ? 1U : 0U;
    }
    return cell;
}

/* The largest number of a token. */
static int32_t last_of(uint32_t token) {
    const uint32_t split = 1U << tit_slope_config.split;
    if (token < split) {
        return (int32_t)token;
    }
    const uint32_t steps = 1U << tit_slope_config.msb;
    const uint32_t shift = (token - split) / steps + tit_slope_config.split - tit_slope_config.msb;
    return (int32_t)(((steps + (token - split) % steps + 1U) << shift) - 1U);
}

/* Limits with about as many slopes between each two of them, as far as single sizes do not take more. */
static void set_limits(const uint32_t *sizes, uint32_t levels, int32_t *limits) {
    uint64_t total = 0;
    uint32_t last = 0;
    for (uint32_t t = 0; t < TIT_SLOPE_TOKENS; ++t) {
        total += sizes[t];
        last = (sizes[t] > 0U) ? t : last;
    }
    uint64_t done = 0; /* slopes on the levels so far */
    uint64_t below = 0;
    uint32_t count = 0;
    for (uint32_t t = 0; t < last && count + 1U < levels; ++t) {
        below += sizes[t];
        if ((below - done) * (levels - count) >= total - done) {
            limits[count++] = last_of(t);
            done = below;
        }
    }
    for (; count + 1U < levels; ++count) {
        limits[count] = NO_LIMIT;
    }
}

void tit_slopes_set_limits(tit_slope_plan *plan, const tit_slope_sizes *sizes) {
    set_limits(sizes->inner, TIT_SLOPE_INNER, plan->inner);
    set_limits(sizes->outer, TIT_SLOPE_OUTER, plan->outer);
}

static uint32_t number_of(const tit_slope_plan *p, const tit_slope_rows *r, uint32_t x, const uint32_t *tags) {
    const near n = near_at(r, x);
    const uint32_t cell = cell_of(p, &n);
    const int32_t guess = ((p->means >> cell & 1U) != 0U) ? mean_of(&n) : gradient_of(&n);
    const tit_token t = tit_tokenize(tit_slope_config, tit_pack_signed(r->at[x] - guess));
    return t.extra | t.token << TIT_SLOPE_TOKEN_SHIFT | tags[cell];
}

#if TIT_VECTORS
TIT_AVX2 static ALWAYS_INLINE __m256i load(const int32_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

TIT_AVX2 static ALWAYS_INLINE void store(uint32_t *to, __m256i v) {
    _mm256_storeu_si256((__m256i *)(void *)to, v);
}

/* What stands around eight samples. */
typedef struct near_eight {
    __m256i left;
    __m256i up;
    __m256i up_left;
    __m256i up_right;
    __m256i down; /* the slope from upper left to up, upside down */
    __m256i inner; /* sizes of slopes */
    __m256i outer;
} near_eight;

TIT_AVX2 static ALWAYS_INLINE near_eight near_eight_at(const int32_t *at, const int32_t *up) {
    near_eight n = {.left = load(at - 1), .up = load(up), .up_left = load(up - 1), .up_right = load(up + 1)};
    n.down = _mm256_sub_epi32(n.up_left, n.up);
    n.inner = _mm256_max_epi32(_mm256_abs_epi32(_mm256_sub_epi32(n.left, n.up_left)), _mm256_abs_epi32(n.down));
    n.outer = _mm256_abs_epi32(_mm256_sub_epi32(n.up, n.up_right));
    return n;
}

/* The numbers of cells, from the sizes of their slopes. */
TIT_AVX2 static ALWAYS_INLINE __m256i find_cells(const tit_slope_plan *p, const near_eight *n) {
    __m256i level = _mm256_setzero_si256();
    __m256i cell = _mm256_setzero_si256();
    for (uint32_t i = 0; i < TIT_SLOPE_INNER - 1; ++i) {
        level = _mm256_sub_epi32(level, _mm256_cmpgt_epi32(n->inner, _mm256_set1_epi32(p->inner[i])));
    }
    for (uint32_t i = 0; i < TIT_SLOPE_OUTER - 1; ++i) {
        cell = _mm256_sub_epi32(cell, _mm256_cmpgt_epi32(n->outer, _mm256_set1_epi32(p->outer[i])));
    }
    static_assert(TIT_SLOPE_OUTER == 3, "the level is added three times");
    return _mm256_add_epi32(cell, _mm256_add_epi32(level, _mm256_add_epi32(level, level)));
}

/* Numbers with their tokens above. As a float, a number has most of its token in its exponent and first bits. */
TIT_AVX2 static ALWAYS_INLINE __m256i tokenize(__m256i numbers) {
    static_assert(TIT_SLOPE_CELLS <= 32 && TIT_SLOPE_TOKEN_SHIFT == 17, "for 16 raw bits at most");
    const __m256i one = _mm256_set1_epi32(1);
    const __m256i is_large = _mm256_cmpgt_epi32(numbers, _mm256_set1_epi32(15));
    const __m256i floats = _mm256_castps_si256(_mm256_cvtepi32_ps(numbers));
    const __m256i large = _mm256_sub_epi32(_mm256_srli_epi32(floats, 21), _mm256_set1_epi32(127 * 4));
    const __m256i raw = _mm256_sub_epi32(_mm256_srli_epi32(floats, 23), _mm256_set1_epi32(127 + 2));
    const __m256i extra = _mm256_and_si256(numbers, _mm256_sub_epi32(_mm256_sllv_epi32(one, raw), one));
    const __m256i with_extra = _mm256_or_si256(extra, _mm256_slli_epi32(large, TIT_SLOPE_TOKEN_SHIFT));
    return _mm256_blendv_epi8(_mm256_slli_epi32(numbers, TIT_SLOPE_TOKEN_SHIFT), with_extra, is_large);
}

/* One of 24 entries for each cell. */
TIT_AVX2 static ALWAYS_INLINE __m256i look_up(const __m256i tables[3], __m256i cells) {
    static_assert(TIT_SLOPE_CELLS == 24, "three tables of eight");
    const __m256 first = _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(tables[0], cells));
    const __m256 second = _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(tables[1], cells));
    const __m256 third = _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(tables[2], cells));
    const __m256 low = _mm256_blendv_ps(first, second, _mm256_castsi256_ps(_mm256_slli_epi32(cells, 28)));
    return _mm256_castps_si256(_mm256_blendv_ps(low, third, _mm256_castsi256_ps(_mm256_slli_epi32(cells, 27))));
}

/* Describes a row with one above it as far as whole vectors go, and returns how far that is. */
TIT_AVX2 static uint32_t describe_fast(const tit_slope_plan *p, const tit_slope_rows *r, const uint32_t *tags,
                                       uint32_t *numbers) {
    const int32_t *at = r->at;
    const int32_t *up = r->up;
    const int32_t *up_up = (r->up_up != NULL) ? r->up_up : up;
    const __m256i means = _mm256_set1_epi32((int32_t)p->means);
    const __m256i tables[3] = {load((const int32_t *)tags), load((const int32_t *)tags + 8),
                               load((const int32_t *)tags + 16)};
    uint32_t x = 0;
    for (; x + LANES <= r->width; x += LANES) {
        const near_eight n = near_eight_at(at + x, up + x);
        __m256i left_left = load(at + x - 2);
        if (x == 0U) {
            left_left = _mm256_insert_epi32(left_left, at[0], 1); /* the second pixel has one to its left, not two */
        }
        const __m256i sloped = _mm256_sub_epi32(n.left, n.down);
        const __m256i gradient =
            _mm256_max_epi32(_mm256_min_epi32(sloped, _mm256_max_epi32(n.left, n.up)), _mm256_min_epi32(n.left, n.up));
        /* 6 up - 2 up_up + 7 left + left_left + up_right_right + 3 up_right + 8 */
        const __m256i thrice = _mm256_add_epi32(_mm256_slli_epi32(n.up, 1), n.up);
        const __m256i twice = _mm256_slli_epi32(_mm256_sub_epi32(thrice, load(up_up + x)), 1);
        const __m256i sides = _mm256_add_epi32(_mm256_sub_epi32(_mm256_slli_epi32(n.left, 3), n.left), left_left);
        const __m256i rights =
            _mm256_add_epi32(_mm256_add_epi32(_mm256_slli_epi32(n.up_right, 1), n.up_right), load(up + x + 2));
        const __m256i sum =
            _mm256_add_epi32(_mm256_add_epi32(twice, sides), _mm256_add_epi32(rights, _mm256_set1_epi32(8)));
        const __m256i below = _mm256_srli_epi32(_mm256_srai_epi32(sum, 31), 28); /* so that division is towards 0 */
        const __m256i mean = _mm256_srai_epi32(_mm256_add_epi32(sum, below), 4);
        const __m256i cells = find_cells(p, &n);
        const __m256i takes_mean = _mm256_sllv_epi32(means, _mm256_sub_epi32(_mm256_set1_epi32(31), cells));
        const __m256i guess = _mm256_castps_si256(_mm256_blendv_ps(
            _mm256_castsi256_ps(gradient), _mm256_castsi256_ps(mean), _mm256_castsi256_ps(takes_mean)));
        const __m256i error = _mm256_sub_epi32(load(at + x), guess);
        const __m256i packed = _mm256_xor_si256(_mm256_add_epi32(error, error), _mm256_srai_epi32(error, 31));
        store(numbers + x, _mm256_or_si256(tokenize(packed), look_up(tables, cells)));
    }
    return x;
}

TIT_AVX2 static uint32_t measure_fast(tit_slope_sizes *sizes, const tit_slope_rows *r) {
    uint32_t x = 0;
    for (; x + LANES <= r->width; x += LANES) {
        const near_eight n = near_eight_at(r->at + x, r->up + x);
        uint32_t inner[LANES];
        uint32_t outer[LANES];
        store(inner, _mm256_srli_epi32(tokenize(n.inner), TIT_SLOPE_TOKEN_SHIFT));
        store(outer, _mm256_srli_epi32(tokenize(n.outer), TIT_SLOPE_TOKEN_SHIFT));
        for (uint32_t i = 0; i < LANES; ++i) {
            sizes->inner[inner[i]] += 1U;
            sizes->outer[outer[i]] += 1U;
        }
    }
    return x;
}

/* Puts the format's stand-ins beside a row that has one above it. */
static void fill_edges(const tit_slope_rows *r) {
    r->up[-1] = r->up[0];
    r->up[r->width] = r->up[r->width + 1U] = r->up[r->width - 1U];
    r->at[-1] = r->at[-2] = r->up[0];
}
#endif

void tit_slopes_measure(tit_slope_sizes *sizes, const tit_slope_rows *rows) {
    uint32_t x = 0;
#if TIT_VECTORS
    if (rows->up != NULL && tit_cpu_has_vectors()) {
        fill_edges(rows);
        x = measure_fast(sizes, rows);
    }
#endif
    for (; x < rows->width; ++x) {
        const near n = near_at(rows, x);
        sizes->inner[tit_tokenize(tit_slope_config, (uint32_t)inner_size(&n)).token] += 1U;
        sizes->outer[tit_tokenize(tit_slope_config, (uint32_t)outer_size(&n)).token] += 1U;
    }
}

void tit_slopes_describe(const tit_slope_plan *plan, const tit_slope_rows *rows, const uint32_t tags[TIT_SLOPE_CELLS],
                         uint32_t *numbers) {
    uint32_t x = 0;
#if TIT_VECTORS
    if (rows->up != NULL && tit_cpu_has_vectors()) {
        fill_edges(rows);
        x = describe_fast(plan, rows, tags, numbers);
    }
#endif
    for (; x < rows->width; ++x) {
        numbers[x] = number_of(plan, rows, x, tags);
    }
}

static float cost_of(const uint32_t *counts) {
    uint64_t raw = 0;
    for (uint32_t t = 0; t < TIT_SLOPE_TOKENS; ++t) {
        raw += (uint64_t)counts[t] * tit_slope_raw_bits(t);
    }
    return tit_counts_cost(counts, TIT_SLOPE_TOKENS) + (float)raw;
}

void tit_slopes_choose(tit_slope_plan *plan, uint32_t (*seen)[TIT_SLOPE_TOKENS], uint32_t tokens,
                       uint32_t (*counts)[TIT_TOKENS]) {
    plan->means = 0;
    for (uint32_t k = 0; k < TIT_SLOPE_CELLS; ++k) {
        const bool takes_mean = cost_of(seen[TIT_SLOPE_CELLS + k]) < cost_of(seen[k]);
        const uint32_t *chosen = seen[takes_mean ? TIT_SLOPE_CELLS + k : k];
        plan->means |= (takes_mean ? 1U : 0U) << k;
        for (uint32_t t = 0; t < TIT_SLOPE_TOKENS; ++t) {
            counts[k][t] = chosen[t] * SEEN_WEIGHT + ((t < tokens) ? 1U : 0U);
        }
    }
}

/* Some slopes, of which the steepest one counts, and what follows on each of its levels. */
typedef struct slope_question {
    const tit_property *slopes;
    uint32_t slope_count;
    const int32_t *limits;
    const uint32_t *parts;
} slope_question;

/* Asks which of the levels from first to last a slope is on, with its sign, and then for the next slope. */
static uint32_t ask_level(tit_tree *tree, const slope_question *q, uint32_t slope, uint32_t steepest, int32_t first,
                          int32_t last, int32_t levels) {
    if (first == last) {
        const uint32_t level = (uint32_t)abs(first);
        const uint32_t most = (level > steepest) ? level : steepest;
        return (slope + 1U < q->slope_count) ? ask_level(tree, q, slope + 1U, most, 1 - levels, levels - 1, levels)
                                             : q->parts[most];
    }
    const int32_t middle = first + (last - first + 1) / 2; /* the first one that goes above */
    const int32_t threshold = (middle > 0) ? q->limits[middle - 1] : -q->limits[-middle] - 1;
    const uint32_t below = ask_level(tree, q, slope, steepest, first, middle - 1, levels);
    const uint32_t above = ask_level(tree, q, slope, steepest, middle, last, levels);
    return tit_ask(tree, q->slopes[slope], threshold, below, above);
}

static uint32_t ask_slopes(tit_tree *tree, const slope_question *q, uint32_t most_levels) {
    int32_t levels = 1;
    while (levels < (int32_t)most_levels && q->limits[levels - 1] != NO_LIMIT) {
        levels += 1;
    }
    return ask_level(tree, q, 0U, 0U, 1 - levels, levels - 1, levels);
}

uint32_t tit_slopes_ask(tit_tree *tree, const tit_slope_plan *plan, const uint8_t *codes, uint32_t first_context) {
    static const tit_property inner_slopes[2] = {TIT_LEFT_SLOPE, TIT_UP_SLOPE};
    static const tit_property outer_slope[1] = {TIT_RIGHT_SLOPE};
    uint32_t leaves[TIT_SLOPE_CELLS];
    uint32_t parts[TIT_SLOPE_INNER];
    for (uint32_t k = 0; k < TIT_SLOPE_CELLS; ++k) {
        const uint32_t takes_mean = plan->means >> k & 1U;
        uint32_t same = 0; /* a cell that is read alike */
        while (same < k && (codes[same] != codes[k] || (plan->means >> same & 1U) != takes_mean)) {
            same += 1U;
        }
        leaves[k] = (same < k) ? leaves[same]
                               : tit_add_leaf(tree, (takes_mean != 0U) ? TIT_PREDICT_WIDE : TIT_PREDICT_GRADIENT, 0,
                                              (uint8_t)(first_context + k));
    }
    for (uint32_t i = 0; i < TIT_SLOPE_INNER; ++i) {
        const slope_question outer = {outer_slope, 1U, plan->outer, leaves + (size_t)i * TIT_SLOPE_OUTER};
        parts[i] = ask_slopes(tree, &outer, TIT_SLOPE_OUTER);
    }
    const slope_question inner = {inner_slopes, 2U, plan->inner, parts};
    return ask_slopes(tree, &inner, TIT_SLOPE_INNER);
}
