#include "read_lanes.h"

#include "read_levels.h"
#include "read_numbers.h"
#include "read_pairs.h"
#include "read_set_lanes.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    ERROR_SHIFT = 6, /* where the levels stand in the number of a cell */
    BEFORE_SHIFT = 3,
    LIGHT_ERROR_SHIFT = 7, /* and where nothing is weighed, as there are more levels of slopes then */
    LIGHT_BEFORE_SHIFT = 4,
    MOST_BEFORE = 7,
    MOST_SLOPES = 7,
    MOST_ERRORS = TIT_LANE_LEVELS - 1,
    GRADIENT = TIT_LANE_COPY, /* in a number: predicted by the gradient */
    UNSET = UINT16_MAX,
    LARGEST = 510, /* samples up to this size keep all sums of the predictor within 16 bits, */
    LARGEST_ERROR = INT16_MAX / 3, /* and so do errors up to this one, in eighths */
    GUESSES = TIT_GUESSES,
    HALVES = TIT_MOST_LANES / TIT_LANES,
    FEW_ERRORS = 8, /* limits that most trees do with */
    FEW_SLOPES = 5,
    LIGHT_ERRORS = 3, /* as many as there may be where nothing is weighed */
    LIGHT_SLOPES = 10,
    LIGHT_FEW_ERRORS = 2,
    LIGHT_FEW_SLOPES = 6,
    AXES = 6,
    MOST_ALONE = 3, /* groups of numbers that are read sooner one by one */
};

/* A box of levels that lead to a node. Those of errors and slopes have a sign. */
typedef struct box {
    int8_t least[AXES]; /* as the axes are */
    int8_t most[AXES];
} box;

typedef enum axis {
    AXIS_ERROR = 0,
    AXIS_BEFORE,
    AXIS_LEFT_SLOPE,
    AXIS_UP_SLOPE,
    AXIS_RIGHT_SLOPE, /* this one and the next only count where nothing is weighed */
    AXIS_UPPER_SLOPE,
} axis;

static int32_t axis_of(int16_t property, bool is_light) {
    switch (property) {
    case TIT_WEIGHTED_ERROR:
    case TIT_LEFT_LESS_GUESS: /* never both in one channel */
        return AXIS_ERROR;
    case TIT_BEFORE + 2:
        return AXIS_BEFORE;
    case TIT_LEFT_SLOPE:
        return AXIS_LEFT_SLOPE;
    case TIT_UP_SLOPE:
        return AXIS_UP_SLOPE;
    case TIT_RIGHT_SLOPE:
        return is_light ? AXIS_RIGHT_SLOPE : -1;
    case TIT_UPPER_SLOPE:
        return is_light ? AXIS_UPPER_SLOPE : -1;
    default:
        return -1;
    }
}

/* Sizes at which answers change, in order. Both signs share them. */
typedef struct limit_list {
    int32_t of[TIT_LANE_LEVELS];
    uint32_t count;
} limit_list;

static bool add_limit(limit_list *list, int32_t limit, uint32_t most) {
    uint32_t at = 0;
    while (at < list->count && list->of[at] < limit) {
        at += 1U;
    }
    if (at < list->count && list->of[at] == limit) {
        return true;
    }
    if (list->count == most) {
        return false;
    }
    memmove(list->of + at + 1U, list->of + at, (list->count - at) * sizeof *list->of);
    list->of[at] = limit;
    list->count += 1U;
    return true;
}

static int32_t size_limit(int32_t value) {
    return (value >= 0) ? value : -1 - value;
}

static uint32_t find_limit(const limit_list *list, int32_t limit) {
    uint32_t at = 0;
    while (list->of[at] != limit) {
        at += 1U;
    }
    return at;
}

/* Whether nothing that lanes hold goes beyond the limit of a question, so that its answer is known. */
static bool is_out_of_reach(int32_t value) {
    return size_limit(value) >= LARGEST_ERROR;
}

/* Whether a leaf predicts in one of the two ways of its channel, and leaves the number as it is. */
static bool is_leaf_known(const tit_read_node *n, bool is_light) {
    const uint8_t other = (uint8_t)(is_light ? TIT_PREDICT_MEAN : TIT_PREDICT_WEIGHTED);
    return (n->predictor == (uint8_t)TIT_PREDICT_GRADIENT || n->predictor == other) && n->value == 0 &&
           n->multiplier == 1U;
}

/* Lists the limits of a tree in which only the known properties are asked for. */
static bool find_limits(const tit_read_tree *tree, bool is_light, limit_list lists[3]) {
    static const uint32_t most[2][3] = {{MOST_ERRORS, MOST_BEFORE, MOST_SLOPES},
                                        {LIGHT_ERRORS, MOST_BEFORE, LIGHT_SLOPES}};
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            if (!is_leaf_known(n, is_light)) {
                return false;
            }
            continue;
        }
        const int32_t a = axis_of(n->property, is_light);
        if (a < 0 || (a == AXIS_BEFORE && n->value < 0)) {
            return false;
        }
        const uint32_t list = (a > AXIS_BEFORE) ? 2U : (uint32_t)a;
        if (!is_out_of_reach(n->value) &&
            !add_limit(&lists[list], size_limit(n->value), most[is_light ? 1 : 0][list])) {
            return false;
        }
    }
    return true;
}

/* Whether a tree does without the weighted guess, or false for known when it asks how far both guesses missed. */
static bool is_light(const tit_read_tree *tree, bool *known) {
    bool weighs = false;
    bool misses = false;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        weighs = weighs || n->property == TIT_WEIGHTED_ERROR ||
                 (n->property == TIT_READ_LEAF && n->predictor == (uint8_t)TIT_PREDICT_WEIGHTED);
        misses = misses || n->property == TIT_LEFT_LESS_GUESS;
    }
    *known = !weighs || !misses;
    return !weighs;
}

static int32_t smallest_size(const box *b, axis a) {
    return (b->least[a] > 0) ? b->least[a] : (b->most[a] < 0) ? -b->most[a] : 0;
}

static int32_t largest_size(const box *b, axis a) {
    return (b->most[a] > -b->least[a]) ? b->most[a] : -b->least[a];
}

static int32_t larger(int32_t a, int32_t b) {
    return (a > b) ? a : b;
}

/* Gives a leaf to all cells of a box. False when a cell would need two. */
static bool fill_box(tit_lane_channel *c, const box *b, uint16_t leaf) {
    const uint32_t error_shift = c->is_light ? LIGHT_ERROR_SHIFT : ERROR_SHIFT;
    const uint32_t before_shift = c->is_light ? LIGHT_BEFORE_SHIFT : BEFORE_SHIFT;
    const int32_t axes = c->is_light ? AXES : AXIS_RIGHT_SLOPE;
    int32_t first_slope = 0;
    int32_t last_slope = 0;
    for (int32_t a = AXIS_LEFT_SLOPE; a < axes; ++a) {
        first_slope = larger(first_slope, smallest_size(b, (axis)a));
        last_slope = larger(last_slope, largest_size(b, (axis)a));
    }
    for (int32_t e = smallest_size(b, AXIS_ERROR); e <= largest_size(b, AXIS_ERROR); ++e) {
        for (int32_t k = b->least[AXIS_BEFORE]; k <= b->most[AXIS_BEFORE]; ++k) {
            uint16_t *cells = c->leaves + ((e << error_shift) | (k << before_shift));
            for (int32_t s = first_slope; s <= last_slope; ++s) {
                if (cells[s] != UNSET && cells[s] != leaf) {
                    return false;
                }
                cells[s] = leaf;
            }
        }
    }
    return true;
}

/* Turns a tree into a table. Nodes stand before those that they lead to, so one pass finds all boxes. */
static bool fill_channel(tit_lane_channel *c, const tit_read_tree *tree, const tit_codes *codes, box *boxes) {
    limit_list lists[3] = {{{0}, 0}};
    bool is_known;
    c->is_light = is_light(tree, &is_known);
    if (!is_known || !find_limits(tree, c->is_light, lists)) {
        return false;
    }
    memset(c->leaves, 0xFF, sizeof c->leaves);
    const int8_t errors = (int8_t)lists[0].count;
    const int8_t slopes = (int8_t)lists[2].count;
    for (uint32_t k = 0; k < AXES; ++k) {
        boxes[0].least[k] = (int8_t)-slopes;
        boxes[0].most[k] = slopes;
    }
    boxes[0].least[AXIS_ERROR] = (int8_t)-errors;
    boxes[0].most[AXIS_ERROR] = errors;
    boxes[0].least[AXIS_BEFORE] = 0;
    boxes[0].most[AXIS_BEFORE] = (int8_t)lists[1].count;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        const box here = boxes[i];
        bool is_empty = false;
        for (uint32_t k = 0; k < AXES; ++k) {
            is_empty = is_empty || here.least[k] > here.most[k];
        }
        if (n->property == TIT_READ_LEAF) {
            const uint32_t marked = (n->predictor == (uint8_t)TIT_PREDICT_GRADIENT) ? codes->count : 0U;
            const uint32_t slots = (n->next + marked) << codes->log_alphabet;
            if (!is_empty && (slots >= (uint32_t)UNSET || !fill_box(c, &here, (uint16_t)slots))) {
                return false;
            }
            continue;
        }
        const int32_t a = axis_of(n->property, c->is_light);
        box *above = &boxes[n->next];
        box *below = above + 1;
        *above = *below = here;
        if (is_out_of_reach(n->value)) {
            box *never = (n->value >= 0) ? above : below;
            never->least[a] = 1;
            never->most[a] = 0;
            continue;
        }
        const uint32_t limit = find_limit(&lists[(a > AXIS_BEFORE) ? 2 : a], size_limit(n->value));
        const int32_t level = (n->value >= 0) ? (int32_t)limit : -1 - (int32_t)limit;
        above->least[a] = (int8_t)larger(level + 1, here.least[a]);
        below->most[a] = (int8_t)-larger(-level, -here.most[a]);
    }
    for (uint32_t i = 0; i < MOST_ERRORS; ++i) {
        c->error_limits[i] = (i < lists[0].count) ? (int16_t)lists[0].of[i] : (int16_t)INT16_MAX;
    }
    for (uint32_t i = 0; i < TIT_LANE_LEVELS - 1; ++i) {
        c->slope_limits[i] = (i < lists[2].count) ? (int16_t)lists[2].of[i] : (int16_t)INT16_MAX;
    }
    c->error_count = lists[0].count;
    c->slope_count = lists[2].count;
    c->before_count = lists[1].count;
    for (uint32_t i = 0; i < c->before_count; ++i) {
        c->before_limits[i] = (int16_t)lists[1].of[i];
    }
    return true;
}

static bool pack_codes(const tit_codes *codes, tit_lane_plan *plan) {
    bool fits = true;
    for (uint32_t c = 0; c < codes->count && fits; ++c) {
        const tit_uint_config config = codes->configs[c];
        fits = config.lsb == 0U && tit_lane_pack_code(codes, c, false, plan->slots);
    }
    const size_t count = (size_t)codes->count << codes->log_alphabet;
    const uint32_t mark = (uint32_t)GRADIENT << (TIT_LANE_FREQ_BITS + TIT_LANE_RAW_BITS);
    for (size_t i = 0; i < count && fits; ++i) {
        plan->slots[count + i] = plan->slots[i];
        plan->slots[count + i].own |= mark;
        plan->slots[count + i].other |= mark;
    }
    return fits;
}

/* Whether a list of transforms is empty or one of colours, whose number is given then, or else 0. */
static bool is_colour_only(const tit_modular *m, uint32_t *colour_type) {
    *colour_type = 0;
    if (m->transform_count == 1U && m->transforms[0].kind == TIT_TRANSFORM_COLOUR && m->transforms[0].first == 0U) {
        *colour_type = m->transforms[0].colour_type;
        return true;
    }
    return m->transform_count == 0U;
}

/* Whether all planes are samples that groups hold, in codes of the frame. */
static bool is_shape_known(const tit_frame_context *c, const tit_read_frame *frame) {
    const uint32_t planes = tit_plane_count(&c->kinds);
    const tit_modular *m = &frame->shared;
    uint32_t colour_type;
    return frame->local && m->count == planes && is_colour_only(m, &colour_type) && planes <= TIT_LANE_CHANNELS &&
           planes >= 1U && frame->coding != NULL && frame->here == 0U;
}

static bool is_weighted(const tit_read_frame *frame) {
    const tit_codes *codes = &frame->coding->codes;
    const uint32_t odd = 1U << TIT_CHANNEL | 1U << TIT_WEIGHTED_ERROR | 1U << TIT_LEFT_LESS_GUESS |
                         1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE | 1U << TIT_UPPER_SLOPE;
    return !codes->prefix && !codes->copies && (frame->coding->tree.asked & ~odd) == 0U &&
           frame->coding->tree.earlier <= 1U;
}

/* Leaves plan null when the frame is no photograph. */
static titellus_status open_photo(const tit_frame_context *c, const tit_read_frame *frame, tit_lane_plan **plan) {
    if (!is_weighted(frame)) {
        return TITELLUS_OK;
    }
    const tit_coding *coding = frame->coding;
    tit_lane_plan *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    tit_read_tree pruned = {.nodes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *pruned.nodes)};
    box *boxes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *boxes);
    if (p != NULL) {
        p->channels = tit_plane_count(&c->kinds);
        p->log_alphabet = coding->codes.log_alphabet;
        p->slots = tit_guard_calloc(c->guard, (size_t)coding->codes.count << p->log_alphabet, 2U * sizeof *p->slots);
    }
    bool fits = false;
    if (p != NULL && p->slots != NULL && pruned.nodes != NULL && boxes != NULL) {
        fits = pack_codes(&coding->codes, p);
        for (uint32_t i = 0; i < p->channels && fits; ++i) {
            tit_tree_prune(&coding->tree, i, 0U, &pruned);
            fits = tit_guard_spend(c->guard, pruned.count) && fill_channel(&p->of[i], &pruned, &coding->codes, boxes);
        }
    }
    tit_guard_free(c->guard, pruned.nodes);
    tit_guard_free(c->guard, boxes);
    if (!fits) {
        tit_lane_plan_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    *plan = p;
    return TITELLUS_OK;
}

/* A plan for one of the other ways to read, which it takes over. */
static titellus_status wrap_plan(tit_guard *guard, const tit_lane_plan *parts, tit_lane_plan **plan) {
    tit_lane_plan *p = tit_guard_alloc(guard, 1U, sizeof *p);
    if (p == NULL) {
        tit_number_plan_close(guard, parts->numbers);
        tit_level_plan_close(guard, parts->levels);
        tit_pairs_plan_close(guard, parts->pairs);
        tit_set_plan_close(guard, parts->sets);
        return tit_guard_status(guard);
    }
    *p = *parts;
    *plan = p;
    return TITELLUS_OK;
}

titellus_status tit_lane_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_lane_plan **plan) {
    tit_lane_plan parts = {.channels = tit_plane_count(&c->kinds)};
    titellus_status status = TITELLUS_OK;
    *plan = NULL;
    if (tit_cpu_has_avx2() && is_shape_known(c, frame)) {
        status = open_photo(c, frame, plan);
        if (status == TITELLUS_OK && *plan == NULL) {
            status = tit_level_plan_open(c, frame, &parts.levels);
        }
        if (status == TITELLUS_OK && *plan == NULL && parts.levels == NULL) {
            status = tit_pairs_plan_open(c, frame, &parts.pairs);
        }
        if (status == TITELLUS_OK && *plan == NULL && parts.levels == NULL && parts.pairs == NULL) {
            status = tit_set_plan_open(c, frame, &parts.sets);
        }
    }
    if (status == TITELLUS_OK && *plan == NULL && parts.levels == NULL && parts.pairs == NULL && parts.sets == NULL) {
        status = tit_number_plan_open(c, frame, &parts.numbers);
    }
    const bool is_other = parts.numbers != NULL || parts.levels != NULL || parts.pairs != NULL || parts.sets != NULL;
    return (status == TITELLUS_OK && is_other) ? wrap_plan(c->guard, &parts, plan) : status;
}

void tit_lane_plan_close(tit_guard *guard, tit_lane_plan *plan) {
    if (plan != NULL) {
        tit_number_plan_close(guard, plan->numbers);
        tit_level_plan_close(guard, plan->levels);
        tit_pairs_plan_close(guard, plan->pairs);
        tit_set_plan_close(guard, plan->sets);
        tit_guard_free(guard, plan->slots);
        tit_guard_free(guard, plan);
    }
}

/* What all lanes of a batch read with, eight or sixteen of them. */
typedef struct reader {
    tit_lane_source sources[HALVES];
    tit_lane_state at[HALVES];
    __m256i largest; /* size of a sample of each lane, in 16 bits */
    __m256i largest_error;
    uint16_t widths[TIT_MOST_LANES];
    uint16_t heights[TIT_MOST_LANES];
    const tit_lane_plan *plan;
    int16_t *errors; /* of the row above, in eighths; the row being read takes their place */
    uint16_t *parts; /* the same for the four guesses that are weighed, without sign and in whole numbers */
    uint8_t *before; /* levels of the channel before for the row being read, moved to their place in a cell */
} reader;

/*
 * The samples to the left and above, and what is known of their errors, in 16 bits for each lane. Samples are whole
 * numbers here; guesses and errors are eighths of them.
 */
typedef struct near_lanes {
    __m256i left;
    __m256i up;
    __m256i corner;
    __m256i error_left;
    __m256i error_up;
    __m256i error_corner;
    __m256i size_left; /* of these errors */
    __m256i size_up;
    __m256i size_corner;
    __m256i parts_left[GUESSES]; /* in packs */
    __m256i parts_up[GUESSES];
    __m256i parts_before[GUESSES]; /* sums of the last step */
    __m256i miss; /* the last sample less its gradient, where nothing is weighed */
    __m256i up_right; /* kept there as well */
} near_lanes;

/* What is known about a row before it is read. */
typedef struct row_kind {
    uint32_t lanes; /* that lie side by side in memory: LANES, or twice as many */
    uint32_t errors; /* how many limits are looked at */
    uint32_t slopes;
    bool is_top; /* nothing stands above */
    bool has_before;
    bool is_light; /* as the channel is */
} row_kind;

/*
 * A row of 16 bits for each lane. The numbers of a half are the lower four in both parts of a vector, or the higher four:
 * they are spread to 32 bits, and packed again, without a way across the vector. Eight lanes make up the first half.
 */
TIT_LANE_INLINE __m256i load_row(const void *from, uint32_t lanes) {
    if (lanes == LANES) {
        return _mm256_permute4x64_epi64(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)from)), 0x10);
    }
    return _mm256_loadu_si256((const __m256i *)from);
}

TIT_LANE_INLINE void store_row(void *to, __m256i v, uint32_t lanes) {
    if (lanes == LANES) {
        _mm_storeu_si128((__m128i *)to, _mm256_castsi256_si128(_mm256_permute4x64_epi64(v, 0x08)));
    } else {
        _mm256_storeu_si256((__m256i *)to, v);
    }
}

/* Rows that nothing else looks at stay in the order of the vectors, with room for all lanes. */
TIT_LANE_INLINE __m256i load_words(const void *from) {
    return _mm256_loadu_si256((const __m256i *)from);
}

TIT_LANE_INLINE void store_words(void *to, __m256i v) {
    _mm256_storeu_si256((__m256i *)to, v);
}

/*
 * What there is for each guess: with sixteen lanes, a vector for each of them, and with eight, one for two of them, where
 * the second one has the half that would be empty.
 */
TIT_LANE_INLINE uint32_t count_packs(uint32_t lanes) {
    return GUESSES * lanes / TIT_MOST_LANES;
}

TIT_LANE_INLINE __m256i pack_guess(const __m256i guesses[GUESSES], uint32_t pack, uint32_t lanes) {
    return (lanes == LANES) ? _mm256_unpacklo_epi64(guesses[2U * pack], guesses[2U * pack + 1U]) : guesses[pack];
}

/* Where a lane of a half stands in a vector of 16 bits. */
static inline uint32_t word_of(uint32_t half, uint32_t lane) {
    return half * 4U + lane + ((lane >= 4U) ? 4U : 0U);
}

/* Which lane this is in memory. */
static inline uint32_t lane_of(uint32_t half, uint32_t lane, uint32_t lanes) {
    return (lanes == LANES) ? lane : word_of(half, lane);
}

/* Numbers of 32 bits, made of a lower and a higher one of 16 bits for each lane. */
TIT_LANE_INLINE __m256i widen(__m256i low, __m256i high, uint32_t half) {
    return (half == 0U) ? _mm256_unpacklo_epi16(low, high) : _mm256_unpackhi_epi16(low, high);
}

/* 2 to the power of 24 divided by numbers up to 64, rounded down. A float holds every quotient closely enough. */
TIT_LANE_INLINE __m256i divide(__m256i by) {
    return _mm256_cvttps_epi32(_mm256_div_ps(_mm256_set1_ps(16777216.0F), _mm256_cvtepi32_ps(by)));
}

/* The exponents of numbers, less that of the smallest that comes. */
TIT_LANE_INLINE __m256i logarithm_above(__m256i v, int32_t least) {
    const __m256i exponent = _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(v)), 23);
    return _mm256_sub_epi32(exponent, _mm256_set1_epi32(127 + least));
}

/* sizes have the leading bit of the errors plus one, or are 32 to 63 where that is less. */
TIT_LANE_INLINE __m256i weights_of(__m256i errors, __m256i sizes) {
    const __m256i shift = logarithm_above(sizes, 5);
    const __m256i quotient = divide(_mm256_add_epi32(_mm256_srlv_epi32(errors, shift), _mm256_set1_epi32(1)));
    return _mm256_add_epi32(_mm256_srlv_epi32(_mm256_slli_epi32(quotient, 3), shift), _mm256_set1_epi32(4));
}

/* Weights of the four guesses in pairs of 16 bits, their sum, and a number to multiply by instead of dividing. */
typedef struct guess_weights {
    __m256i pairs[2];
    __m256i sum;
    __m256i quotient;
} guess_weights;

/* The numbers of a guess in 32 bits. */
TIT_LANE_INLINE __m256i widen_guess(const __m256i packs[GUESSES], uint32_t guess, uint32_t half, uint32_t lanes) {
    const __m256i zero = _mm256_setzero_si256();
    return (lanes == LANES) ? widen(packs[guess / 2U], zero, guess % 2U) : widen(packs[guess], zero, half);
}

/* For the lanes of a half, by the errors that each guess has made nearby. */
TIT_LANE_INLINE guess_weights find_weights(const __m256i errors[GUESSES], const __m256i sizes[GUESSES], uint32_t half,
                                           uint32_t lanes) {
    __m256i w[GUESSES];
#pragma GCC unroll 4
    for (uint32_t i = 0; i < GUESSES; ++i) {
        w[i] = weights_of(widen_guess(errors, i, half, lanes), widen_guess(sizes, i, half, lanes));
    }
    const __m256i whole = _mm256_add_epi32(_mm256_add_epi32(w[0], w[1]), _mm256_add_epi32(w[2], w[3]));
    /* Without the second highest bit, a conversion cannot round up to the next power of two. */
    const __m256i shift = logarithm_above(_mm256_andnot_si256(_mm256_srli_epi32(whole, 1), whole), 4);
#pragma GCC unroll 4
    for (uint32_t i = 0; i < GUESSES; ++i) {
        w[i] = _mm256_srlv_epi32(w[i], shift);
    }
    guess_weights found;
    found.pairs[0] = _mm256_or_si256(w[0], _mm256_slli_epi32(w[1], 16));
    found.pairs[1] = _mm256_or_si256(w[2], _mm256_slli_epi32(w[3], 16));
    found.sum = _mm256_add_epi32(_mm256_add_epi32(w[0], w[1]), _mm256_add_epi32(w[2], w[3]));
    found.quotient = divide(found.sum);
    return found;
}

/* The mean of guesses, which come in two pairs. */
TIT_LANE_INLINE __m256i weigh_half(__m256i first, __m256i second, const guess_weights *w) {
    __m256i total = _mm256_add_epi32(_mm256_madd_epi16(first, w->pairs[0]), _mm256_madd_epi16(second, w->pairs[1]));
    total = _mm256_add_epi32(total, _mm256_sub_epi32(_mm256_srli_epi32(w->sum, 1), _mm256_set1_epi32(1)));
    const __m256i even = _mm256_mul_epi32(total, w->quotient);
    const __m256i odd = _mm256_mul_epi32(_mm256_srli_epi64(total, 32), _mm256_srli_epi64(w->quotient, 32));
    return _mm256_blend_epi32(_mm256_srli_epi64(even, 24), _mm256_slli_epi64(odd, 8), 0xAA);
}

TIT_LANE_INLINE __m256i weigh_guesses(const __m256i guesses[GUESSES], const guess_weights weights[HALVES],
                                      uint32_t lanes) {
    __m256i means[HALVES] = {_mm256_setzero_si256(), _mm256_setzero_si256()};
#pragma GCC unroll 2
    for (uint32_t h = 0; h < lanes / LANES; ++h) {
        means[h] = weigh_half(widen(guesses[0], guesses[1], h), widen(guesses[2], guesses[3], h), &weights[h]);
    }
    return _mm256_packs_epi32(means[0], means[1]);
}

/* The rows that a step looks at, at its own column. */
typedef struct step_rows {
    int16_t *here;
    const int16_t *up;
    const int16_t *above; /* the row over that one */
} step_rows;

/* How many limits each number exceeds, less than zero. */
TIT_LANE_INLINE __m256i count_exceeded(__m256i v, const int16_t *limits, uint32_t count) {
    __m256i sums[2] = {_mm256_setzero_si256(), _mm256_setzero_si256()}; /* so that none waits for all others */
#pragma GCC unroll 16
    for (uint32_t i = 0; i < count; ++i) {
        sums[i % 2U] = _mm256_add_epi16(sums[i % 2U], _mm256_cmpgt_epi16(v, _mm256_set1_epi16(limits[i])));
    }
    return _mm256_add_epi16(sums[0], sums[1]);
}

/* The number of the cell that each lane comes to. */
TIT_LANE_INLINE __m256i find_cells(const tit_lane_channel *c, __m256i error, __m256i slope, const uint8_t *before,
                                   row_kind kind) {
    const __m256i errors = count_exceeded(error, c->error_limits, kind.errors);
    const __m256i slopes = count_exceeded(slope, c->slope_limits, kind.slopes);
    const __m256i cells =
        _mm256_add_epi16(_mm256_slli_epi16(errors, kind.is_light ? LIGHT_ERROR_SHIFT : ERROR_SHIFT), slopes);
    if (!kind.has_before) {
        return _mm256_sub_epi16(_mm256_setzero_si256(), cells);
    }
    const __m128i levels = _mm_loadu_si128((const __m128i *)(const void *)before);
    const __m128i ordered = (kind.lanes == LANES) ? _mm_shuffle_epi32(levels, 0xD8) : levels;
    return _mm256_sub_epi16(_mm256_cvtepu8_epi16(ordered), cells);
}

/* Finds the slots that lanes come to by the codes of their cells. */
TIT_LANE_INLINE void find_slots(const reader *r, const tit_lane_channel *c, __m256i cells, uint32_t lanes,
                                const uint8_t *from[HALVES][LANES]) {
    uint16_t at[TIT_MOST_LANES] __attribute__((aligned(32)));
    _mm256_store_si256((__m256i *)(void *)at, cells);
    __asm__("" : "+m"(at));
#pragma GCC unroll 2
    for (uint32_t h = 0; h < lanes / LANES; ++h) {
        uint32_t inside[LANES] __attribute__((aligned(32)));
        tit_spread(inside, tit_slot_numbers(&r->sources[h], r->at[h].states));
#pragma GCC unroll 8
        for (uint32_t i = 0; i < LANES; ++i) {
            from[h][i] = (const uint8_t *)(r->sources[h].slots + (c->leaves[at[word_of(h, i)]] + inside[i]));
        }
    }
}

/* The next numbers of a half. */
TIT_LANE_INLINE __m256i read_half(reader *r, uint32_t half, const uint8_t *const from[LANES]) {
    __m256i slot[4];
    tit_load_slots(from, slot);
    return tit_take_numbers(&r->sources[half], &r->at[half], slot, 0U);
}

/* What is found out in a step before its numbers are known. */
typedef struct step_front {
    __m256i up_right;
    __m256i above;
    __m256i error_right;
    __m256i size_right;
    __m256i next_up;
    __m256i next_error;
    __m256i sums[GUESSES]; /* of the errors nearby, in packs */
} step_front;

/* is_last tells which lanes are in their last column, if any can be. */
TIT_LANE_INLINE void look_around(const reader *r, near_lanes *n, step_rows rows, uint32_t x, row_kind kind,
                                 bool is_first, bool may_end, __m256i is_last, step_front *f) {
    const uint32_t lanes = kind.lanes;
    const uint32_t packs = count_packs(lanes);
    const __m256i ended = (lanes == LANES) ? _mm256_unpacklo_epi64(is_last, is_last) : is_last;
#pragma GCC unroll 4
    for (uint32_t i = 0; i < packs; ++i) {
        const __m256i next = load_words(r->parts + ((size_t)(x + 1U) * packs + i) * TIT_MOST_LANES);
        const __m256i here = _mm256_add_epi16(n->parts_up[i], n->parts_left[i]);
        const __m256i right = may_end ? _mm256_blendv_epi8(next, here, ended) : next;
        f->sums[i] = _mm256_add_epi16(_mm256_add_epi16(here, is_first ? here : n->parts_before[i]), right);
        n->parts_before[i] = here;
        n->parts_up[i] = next;
    }
    if (kind.is_top) {
        n->up = n->corner = f->up_right = f->above = n->left;
    } else {
        f->up_right = load_row(rows.up + (size_t)(x + 1U) * lanes, lanes);
        f->above = load_row(rows.above + (size_t)x * lanes, lanes);
    }
    f->error_right = load_words(r->errors + (size_t)(x + 1U) * TIT_MOST_LANES);
    if (is_first) {
        n->error_corner = n->error_up;
        n->size_corner = n->size_up;
        if (!kind.is_top) {
            n->left = n->corner = n->up;
        }
    }
    f->next_up = f->up_right;
    f->next_error = f->error_right;
    if (may_end) {
        f->up_right = _mm256_blendv_epi8(f->up_right, n->up, is_last);
        f->error_right = _mm256_blendv_epi8(f->error_right, n->error_up, is_last);
    }
    f->size_right = _mm256_abs_epi16(f->error_right);
}

/* The four guesses. What slopes add to the last one is a whole number, which keeps sums small. */
TIT_LANE_INLINE void make_guesses(const near_lanes *n, const step_front *f, __m256i guesses[GUESSES]) {
    const __m256i left = _mm256_slli_epi16(n->left, 3);
    const __m256i up = _mm256_slli_epi16(n->up, 3);
    const __m256i both = _mm256_add_epi16(n->error_up, n->error_left);
    const __m256i corners = _mm256_add_epi16(n->error_up, n->error_corner);
    const __m256i down = _mm256_sub_epi16(f->above, n->up);
    const __m256i across = _mm256_sub_epi16(n->corner, n->left);
    const __m256i slopes =
        _mm256_add_epi16(_mm256_slli_epi16(_mm256_add_epi16(down, _mm256_slli_epi16(across, 1)), 1), across);
    const __m256i third = _mm256_srai_epi16(_mm256_add_epi16(corners, f->error_right), 3);
    guesses[0] = _mm256_slli_epi16(_mm256_sub_epi16(_mm256_add_epi16(n->left, f->up_right), n->up), 3);
    guesses[1] = _mm256_sub_epi16(up, _mm256_srai_epi16(_mm256_add_epi16(both, f->error_right), 3));
    guesses[2] = _mm256_sub_epi16(left, _mm256_srai_epi16(_mm256_add_epi16(both, n->error_corner), 3));
    guesses[3] = _mm256_sub_epi16(_mm256_sub_epi16(up, third), slopes);
}

/* Where all guesses are equal, so is their mean, whatever their weights are. */
TIT_LANE_INLINE bool are_alike(const __m256i guesses[GUESSES]) {
    const __m256i unlike = _mm256_or_si256(
        _mm256_or_si256(_mm256_xor_si256(guesses[0], guesses[1]), _mm256_xor_si256(guesses[0], guesses[2])),
        _mm256_xor_si256(guesses[0], guesses[3]));
    return _mm256_testz_si256(unlike, unlike) != 0;
}

/*
 * Reads one sample of every lane, in column x. The processor looks ahead by less than a step, so its parts are laid out
 * to have weights and slots, which both take long and do not need each other, worked out at the same time.
 */
TIT_LANE_INLINE void step(reader *r, const tit_lane_channel *c, near_lanes *n, step_rows rows, uint32_t x,
                          row_kind kind, bool is_first, bool may_end, __m256i is_last) {
    const uint32_t lanes = kind.lanes;
    step_front f;
    look_around(r, n, rows, x, kind, is_first, may_end, is_last, &f);
    const __m256i slope = _mm256_max_epi16(_mm256_abs_epi16(_mm256_sub_epi16(n->left, n->corner)),
                                           _mm256_abs_epi16(_mm256_sub_epi16(n->corner, n->up)));
    const __m256i error_size =
        _mm256_max_epi16(_mm256_max_epi16(n->size_up, f.size_right), _mm256_max_epi16(n->size_corner, n->size_left));
    const __m256i cells = find_cells(c, error_size, slope, r->before + (size_t)x * lanes, kind);
    const uint8_t *from[HALVES][LANES];
    find_slots(r, c, cells, lanes, from);
    __m256i guesses[GUESSES];
    make_guesses(n, &f, guesses);
    const bool is_flat = are_alike(guesses);
    guess_weights weights[HALVES];
    __m256i halves[HALVES] = {_mm256_setzero_si256(), _mm256_setzero_si256()};
    __m256i sizes[GUESSES];
#pragma GCC unroll 4
    for (uint32_t i = 0; i < count_packs(lanes); ++i) {
        sizes[i] = _mm256_or_si256(_mm256_add_epi16(f.sums[i], _mm256_set1_epi16(1)), _mm256_set1_epi16(32));
    }
#pragma GCC unroll 2
    for (uint32_t h = 0; h < lanes / LANES; ++h) {
        if (!is_flat) {
            weights[h] = find_weights(f.sums, sizes, h, lanes);
        }
        halves[h] = read_half(r, h, from[h]);
    }
    const __m256i marked = _mm256_packus_epi32(halves[0], halves[1]);
    __m256i guess = is_flat ? guesses[0] : weigh_guesses(guesses, weights, lanes);

    const __m256i signs =
        _mm256_or_si256(_mm256_xor_si256(n->error_up, n->error_left), _mm256_xor_si256(n->error_up, n->error_corner));
    const __m256i alike = _mm256_cmpgt_epi16(signs, _mm256_setzero_si256());
    const __m256i low = _mm256_min_epi16(n->left, n->up);
    const __m256i high = _mm256_max_epi16(n->left, n->up);
    const __m256i least = _mm256_slli_epi16(_mm256_min_epi16(low, f.up_right), 3);
    const __m256i most = _mm256_slli_epi16(_mm256_max_epi16(high, f.up_right), 3);
    guess = _mm256_blendv_epi8(_mm256_max_epi16(_mm256_min_epi16(guess, most), least), guess, alike);

    const __m256i sloped = _mm256_sub_epi16(_mm256_add_epi16(n->left, n->up), n->corner);
    const __m256i gradient = _mm256_max_epi16(_mm256_min_epi16(sloped, high), low);
    const __m256i weighted = _mm256_srai_epi16(_mm256_add_epi16(guess, _mm256_set1_epi16(3)), 3);
    const __m256i chosen = _mm256_blendv_epi8(weighted, gradient, _mm256_srai_epi16(marked, 15));
    const __m256i numbers = _mm256_and_si256(marked, _mm256_set1_epi16(GRADIENT - 1));
    const __m256i sign = _mm256_sub_epi16(_mm256_setzero_si256(), _mm256_and_si256(numbers, _mm256_set1_epi16(1)));
    const __m256i sample = _mm256_add_epi16(chosen, _mm256_xor_si256(_mm256_srli_epi16(numbers, 1), sign));
    store_row(rows.here + (size_t)x * lanes, sample, lanes);

    const __m256i eighths = _mm256_slli_epi16(sample, 3);
    const __m256i error = _mm256_sub_epi16(guess, eighths);
    store_words(r->errors + (size_t)x * TIT_MOST_LANES, error);
    const uint32_t packs = count_packs(lanes);
    const __m256i samples = (lanes == LANES) ? _mm256_unpacklo_epi64(eighths, eighths) : eighths;
#pragma GCC unroll 4
    for (uint32_t i = 0; i < packs; ++i) {
        const __m256i size = _mm256_abs_epi16(_mm256_sub_epi16(pack_guess(guesses, i, lanes), samples));
        n->parts_left[i] = _mm256_srli_epi16(_mm256_add_epi16(size, _mm256_set1_epi16(3)), 3);
        store_words(r->parts + ((size_t)x * packs + i) * TIT_MOST_LANES, n->parts_left[i]);
    }
    n->corner = n->up;
    n->up = f.next_up;
    n->left = sample;
    n->error_corner = n->error_up;
    n->size_corner = n->size_up;
    n->error_up = f.next_error;
    n->size_up = may_end ? _mm256_abs_epi16(f.next_error) : f.size_right;
    n->error_left = error;
    n->size_left = _mm256_abs_epi16(error);
    r->largest = _mm256_max_epu16(r->largest, _mm256_abs_epi16(sample));
    r->largest_error = _mm256_max_epu16(r->largest_error, n->size_left);
}

/* The same for a channel in which nothing is weighed: samples are predicted by the gradient, or the mean of two. */
TIT_LANE_INLINE void step_light(reader *r, const tit_lane_channel *c, near_lanes *n, step_rows rows, uint32_t x,
                                row_kind kind, bool is_first, bool may_end, __m256i is_last) {
    const uint32_t lanes = kind.lanes;
    n->corner = kind.is_top ? n->left : n->up;
    n->up = kind.is_top ? n->left : is_first ? load_row(rows.up, lanes) : n->up_right;
    if (is_first) {
        n->left = n->corner = n->miss = n->up;
    }
    const __m256i across = _mm256_sub_epi16(n->left, n->corner);
    __m256i slope = _mm256_max_epi16(_mm256_abs_epi16(across), _mm256_abs_epi16(_mm256_sub_epi16(n->corner, n->up)));
    if (!kind.is_top) {
        n->up_right = load_row(rows.up + (size_t)(x + 1U) * lanes, lanes);
        const __m256i right = may_end ? _mm256_blendv_epi8(n->up_right, n->up, is_last) : n->up_right;
        const __m256i above = load_row(rows.above + (size_t)x * lanes, lanes);
        slope = _mm256_max_epi16(slope, _mm256_max_epi16(_mm256_abs_epi16(_mm256_sub_epi16(n->up, right)),
                                                         _mm256_abs_epi16(_mm256_sub_epi16(n->up, above))));
    }
    const __m256i cells = find_cells(c, _mm256_abs_epi16(n->miss), slope, r->before + (size_t)x * lanes, kind);
    const uint8_t *from[HALVES][LANES];
    find_slots(r, c, cells, lanes, from);
    __m256i halves[HALVES] = {_mm256_setzero_si256(), _mm256_setzero_si256()};
#pragma GCC unroll 2
    for (uint32_t h = 0; h < lanes / LANES; ++h) {
        halves[h] = read_half(r, h, from[h]);
    }
    const __m256i marked = _mm256_packus_epi32(halves[0], halves[1]);
    const __m256i numbers = _mm256_and_si256(marked, _mm256_set1_epi16(GRADIENT - 1));
    const __m256i sign = _mm256_sub_epi16(_mm256_setzero_si256(), _mm256_and_si256(numbers, _mm256_set1_epi16(1)));
    const __m256i sloped = _mm256_add_epi16(across, n->up);
    const __m256i gradient =
        _mm256_max_epi16(_mm256_min_epi16(sloped, _mm256_max_epi16(n->left, n->up)), _mm256_min_epi16(n->left, n->up));
    const __m256i both = _mm256_add_epi16(n->left, n->up);
    const __m256i mean = _mm256_srai_epi16(_mm256_sub_epi16(both, _mm256_srai_epi16(both, 15)), 1);
    const __m256i guess = _mm256_blendv_epi8(mean, gradient, _mm256_srai_epi16(marked, 15));
    n->left = _mm256_add_epi16(guess, _mm256_xor_si256(_mm256_srli_epi16(numbers, 1), sign));
    n->miss = _mm256_sub_epi16(n->left, sloped);
    store_row(rows.here + (size_t)x * lanes, n->left, lanes);
    r->largest = _mm256_max_epu16(r->largest, _mm256_abs_epi16(n->left));
}

TIT_LANE_INLINE void step_either(reader *r, const tit_lane_channel *c, near_lanes *n, step_rows rows, uint32_t x,
                                 row_kind kind, bool is_first, bool may_end, __m256i is_last) {
    if (kind.is_light) {
        step_light(r, c, n, rows, x, kind, is_first, may_end, is_last);
    } else {
        step(r, c, n, rows, x, kind, is_first, may_end, is_last);
    }
}

/* What lanes with their mask set have come to is kept; the others stay. */
TIT_LANE_INLINE void keep_reached(reader *kept, const reader *now, __m256i mask, uint32_t lanes) {
    kept->largest = _mm256_blendv_epi8(kept->largest, now->largest, mask);
    kept->largest_error = _mm256_blendv_epi8(kept->largest_error, now->largest_error, mask);
#pragma GCC unroll 2
    for (uint32_t h = 0; h < lanes / LANES; ++h) {
        tit_keep_lanes(&kept->at[h], &now->at[h], widen(mask, mask, h));
    }
}

/* Steps in the first column, in those in between, and in those that may be the last ones of some lanes. */
TIT_LANE_INLINE void read_row(reader *all, const tit_lane_channel *c, step_rows rows, uint32_t narrowest,
                              uint32_t widest, row_kind kind) {
    const uint32_t lanes = kind.lanes;
    const __m256i widths = load_row(all->widths, lanes);
    const __m256i none = _mm256_setzero_si256();
    reader r = *all; /* a copy that nothing else points to */
    near_lanes n;
    memset(&n, 0, sizeof n);
    if (!kind.is_top) {
        n.up = load_row(rows.up, lanes);
    }
    n.error_up = load_words(r.errors);
    n.size_up = _mm256_abs_epi16(n.error_up);
    for (uint32_t i = 0; i < count_packs(lanes); ++i) {
        n.parts_up[i] = load_words(r.parts + (size_t)i * TIT_MOST_LANES);
    }
    __m256i is_last = _mm256_cmpeq_epi16(widths, _mm256_set1_epi16(1));
    step_either(&r, c, &n, rows, 0U, kind, true, true, is_last);
    keep_reached(all, &r, is_last, lanes);
    uint32_t x = 1;
    for (; x + 1U < narrowest; ++x) {
        step_either(&r, c, &n, rows, x, kind, false, false, none);
    }
    for (; x < widest; ++x) {
        is_last = _mm256_cmpeq_epi16(widths, _mm256_set1_epi16((int16_t)(x + 1U)));
        step_either(&r, c, &n, rows, x, kind, false, true, is_last);
        keep_reached(all, &r, is_last, lanes);
    }
}

/* How far the gradient missed in the channel before, as levels that stand in their place in a cell. */
TIT_AVX2 static void find_before(const tit_lane_channel *c, const int16_t *row, const int16_t *up, uint32_t width,
                                 uint32_t lanes, uint8_t *to) {
    const __m256i zero = _mm256_setzero_si256();
    for (uint32_t x = 0; x < width * lanes; x += 2U * LANES) {
        const __m256i here = _mm256_loadu_si256((const __m256i *)(const void *)(row + x));
        /* The lanes in front of the first column are zero, and stand for the sample to its left. */
        const __m256i left = _mm256_loadu_si256((const __m256i *)(const void *)(row + x - lanes));
        __m256i high = left;
        __m256i low = left;
        __m256i guess = left;
        if (up != NULL) {
            const __m256i over = _mm256_loadu_si256((const __m256i *)(const void *)(up + x));
            __m256i corner = _mm256_loadu_si256((const __m256i *)(const void *)(up + x - lanes));
            if (x == 0U) {
                corner = (lanes == LANES) ? _mm256_inserti128_si256(corner, _mm256_castsi256_si128(left), 0) : left;
            }
            high = _mm256_max_epi16(left, over);
            low = _mm256_min_epi16(left, over);
            guess = _mm256_sub_epi16(_mm256_add_epi16(left, over), corner);
        }
        guess = _mm256_max_epi16(_mm256_min_epi16(guess, high), low);
        const __m256i size = _mm256_abs_epi16(_mm256_sub_epi16(here, guess));
        __m256i levels = zero;
        for (uint32_t i = 0; i < c->before_count; ++i) {
            levels = _mm256_sub_epi16(levels, _mm256_cmpgt_epi16(size, _mm256_set1_epi16(c->before_limits[i])));
        }
        levels = _mm256_slli_epi16(levels, c->is_light ? LIGHT_BEFORE_SHIFT : BEFORE_SHIFT);
        const __m256i packed = _mm256_permute4x64_epi64(_mm256_packus_epi16(levels, levels), 0x08);
        _mm_storeu_si128((__m128i *)(void *)(to + x), _mm256_castsi256_si128(packed));
    }
}

typedef void (*row_reading)(reader *r, const tit_lane_channel *c, step_rows rows, uint32_t narrowest, uint32_t widest);

/* These are compiled for each kind of row, so that the many steps in between ask for nothing. */
#define TIT_ROW_READING(name, ...)                                                                                     \
    TIT_AVX2 static void name(reader *r, const tit_lane_channel *c, step_rows rows, uint32_t narrowest,                \
                              uint32_t widest) {                                                                       \
        read_row(r, c, rows, narrowest, widest, (row_kind){__VA_ARGS__});                                              \
    }

#define TIT_FEW .errors = FEW_ERRORS, .slopes = FEW_SLOPES
#define TIT_ALL .errors = MOST_ERRORS, .slopes = MOST_SLOPES
#define TIT_LIGHT_FEW .errors = LIGHT_FEW_ERRORS, .slopes = LIGHT_FEW_SLOPES, .is_light = true
#define TIT_LIGHT_ALL .errors = LIGHT_ERRORS, .slopes = LIGHT_SLOPES, .is_light = true
TIT_ROW_READING(read_top, .lanes = LANES, TIT_ALL, .is_top = true, .has_before = true)
TIT_ROW_READING(read_wide_top, .lanes = TIT_MOST_LANES, TIT_ALL, .is_top = true, .has_before = true)
TIT_ROW_READING(read_few_alone, .lanes = LANES, TIT_FEW)
TIT_ROW_READING(read_few_behind, .lanes = LANES, TIT_FEW, .has_before = true)
TIT_ROW_READING(read_all_behind, .lanes = LANES, TIT_ALL, .has_before = true)
TIT_ROW_READING(read_wide_few_alone, .lanes = TIT_MOST_LANES, TIT_FEW)
TIT_ROW_READING(read_wide_few_behind, .lanes = TIT_MOST_LANES, TIT_FEW, .has_before = true)
TIT_ROW_READING(read_wide_all_behind, .lanes = TIT_MOST_LANES, TIT_ALL, .has_before = true)
TIT_ROW_READING(read_light_top, .lanes = LANES, TIT_LIGHT_ALL, .is_top = true, .has_before = true)
TIT_ROW_READING(read_light_few, .lanes = LANES, TIT_LIGHT_FEW, .has_before = true)
TIT_ROW_READING(read_light_all, .lanes = LANES, TIT_LIGHT_ALL, .has_before = true)
TIT_ROW_READING(read_wide_light_top, .lanes = TIT_MOST_LANES, TIT_LIGHT_ALL, .is_top = true, .has_before = true)
TIT_ROW_READING(read_wide_light_few, .lanes = TIT_MOST_LANES, TIT_LIGHT_FEW, .has_before = true)
TIT_ROW_READING(read_wide_light_all, .lanes = TIT_MOST_LANES, TIT_LIGHT_ALL, .has_before = true)

/* Rows with many limits are read as if there were a channel before: that costs them little. */
static row_reading find_reading(const tit_lane_channel *c, bool has_before, bool is_top, uint32_t lanes) {
    static const row_reading readings[2][4] = {
        {read_top, read_few_alone, read_few_behind, read_all_behind},
        {read_wide_top, read_wide_few_alone, read_wide_few_behind, read_wide_all_behind},
    };
    static const row_reading light[2][3] = {
        {read_light_top, read_light_few, read_light_all},
        {read_wide_light_top, read_wide_light_few, read_wide_light_all},
    };
    const bool is_few = c->error_count <= (c->is_light ? LIGHT_FEW_ERRORS : FEW_ERRORS) &&
                        c->slope_count <= (c->is_light ? LIGHT_FEW_SLOPES : FEW_SLOPES);
    if (c->is_light) {
        return light[(lanes == LANES) ? 0 : 1][is_top ? 0 : is_few ? 1 : 2];
    }
    const uint32_t kind = is_top ? 0U : !is_few ? 3U : has_before ? 2U : 1U;
    return readings[(lanes == LANES) ? 0 : 1][kind];
}

/* A batch between two parts of its reading. */
struct tit_lane_rest {
    uint32_t channel; /* of the next row */
    uint32_t row;
    reader reader;
};

/* Reads rows of a channel from one up to another. */
TIT_AVX2 static void read_rows(reader *r, const tit_lane_batch *b, uint32_t c, uint32_t first, uint32_t end) {
    const uint32_t lanes = b->lanes;
    const tit_lane_channel *channel = &r->plan->of[c];
    const bool has_before = channel->before_count > 0U && c > 0U;
    uint32_t narrowest = b->width;
    for (uint32_t i = 0; i < lanes; ++i) {
        narrowest = (r->widths[i] < narrowest) ? r->widths[i] : narrowest;
    }
    const __m256i heights = load_row(r->heights, lanes);
    if (first == 0U) {
        memset(r->errors, 0, (size_t)(b->width + 1U) * TIT_MOST_LANES * sizeof *r->errors);
        memset(r->parts, 0, (size_t)(b->width + 1U) * lanes * GUESSES * sizeof *r->parts);
        memset(r->before, 0, (size_t)(b->width + 2U) * lanes);
    }
    for (uint32_t y = first; y < end; ++y) {
        int16_t *here = b->samples + c * b->channel + y * b->row;
        const step_rows rows = {here, here - ((y > 0U) ? b->row : 0U), here - ((y < 2U) ? y : 2U) * b->row};
        if (has_before) {
            const int16_t *row = here - b->channel;
            find_before(channel, row, (y > 0U) ? row - b->row : NULL, b->width, lanes, r->before);
        }
        const reader start = *r;
        find_reading(channel, has_before, y == 0U, lanes)(r, channel, rows, narrowest, b->width);
        /* Groups that are lower than the others wait for the next channel. */
        const reader read = *r;
        *r = start;
        keep_reached(r, &read, _mm256_cmpgt_epi16(heights, _mm256_set1_epi16((int16_t)y)), lanes);
    }
}

static bool are_weights_known(const tit_weights *w) {
    static const tit_weights known = {
        .up_share = 4, .left_share = 4, .mixed_shares = {4, 4, 4, 8, 20}, .most = {8U, 8U, 8U, 8U}};
    return memcmp(w, &known, sizeof known) == 0;
}

bool tit_lane_open(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan, uint32_t group,
                   uint32_t *colour_type, tit_lane_stream *s) {
    tit_group_stream g;
    const titellus_status status = tit_frame_open_group(c, frame, group, &g);
    const tit_modular *part = &g.part;
    uint32_t whole_type =
        0; /* a colour transform of the frame is undone after that of the group, of which one is left */
    const bool fits = status == TITELLUS_OK && part->count == plan->channels && part->meta == 0U &&
                      part->shares_coding && is_colour_only(part, colour_type) &&
                      is_colour_only(&frame->shared, &whole_type) && (*colour_type == 0U || whole_type == 0U) &&
                      (plan->levels != NULL || plan->sets != NULL || are_weights_known(&part->weights));
    *colour_type = (whole_type != 0U) ? whole_type : *colour_type;
    tit_modular_close(c->guard, &g.part);
    if (!fits) {
        return false;
    }
    const uint32_t state = (plan->levels != NULL) ? TIT_ANS_INITIAL : tit_in_read(&g.in, 32U);
    return tit_lane_stream_from(&g.in, state, g.start, g.size, s);
}

int16_t *tit_lane_reserve(tit_guard *guard, tit_lane_batch *b, uint32_t channels, uint32_t more_rows) {
    /* A column in front that stays zero, some behind that may be read, and those that are stored with the last one. */
    const size_t lanes = b->lanes;
    b->row = (size_t)(b->width + TIT_LANE_COLUMNS) * lanes;
    b->channel = b->row * b->height;
    const size_t samples = b->channel * channels;
    int16_t *memory = tit_guard_alloc_briefly(guard, samples + more_rows * b->row, sizeof *memory);
    if (memory == NULL) {
        return NULL;
    }
    b->samples = memory + lanes;
    for (size_t at = 0; at < samples; at += b->row) {
        memset(memory + at, 0, lanes * sizeof *memory);
        memset(memory + at + (size_t)(b->width + 1U) * lanes, 0, 2U * lanes * sizeof *memory);
    }
    return memory + samples;
}

static bool reserve_samples(tit_guard *guard, const tit_lane_plan *plan, tit_lane_batch *b, reader *r) {
    /* Errors have room for all lanes in each column, parts take four rows, and levels half a row. */
    const uint32_t error_rows = TIT_MOST_LANES / b->lanes;
    int16_t *rows = tit_lane_reserve(guard, b, plan->channels, error_rows + GUESSES + 1U);
    if (rows != NULL) {
        r->errors = rows;
        r->parts = (uint16_t *)rows + error_rows * b->row;
        r->before = (uint8_t *)(rows + (size_t)(error_rows + GUESSES) * b->row);
    }
    return rows != NULL;
}

bool tit_lane_plan_suits(const tit_lane_plan *plan, uint32_t groups) {
    return (plan->numbers == NULL && plan->sets == NULL) || groups > MOST_ALONE;
}

uint32_t tit_lane_plan_groups(const tit_lane_plan *plan, uint32_t groups, uint32_t threads) {
    if (plan->sets != NULL || plan->numbers != NULL) {
        return TIT_LANES;
    }
    /* Twice the lanes take little longer than one half, of pairs next to nothing, but they leave less for threads. */
    const uint32_t rounds = tit_divide_up(tit_divide_up(groups, TIT_LANES), threads);
    const uint32_t wide_rounds = tit_divide_up(tit_divide_up(groups, TIT_MOST_LANES), threads);
    return (plan->pairs != NULL || wide_rounds < rounds) ? TIT_MOST_LANES : TIT_LANES;
}

/* Marks the lanes whose streams fit what they were read as. */
TIT_AVX2 static void check_lanes(const reader *r, tit_lane_batch *b) {
    uint16_t largest[TIT_MOST_LANES];
    uint16_t largest_error[TIT_MOST_LANES];
    store_row(largest, r->largest, b->lanes);
    store_row(largest_error, r->largest_error, b->lanes);
    for (uint32_t h = 0; h < b->lanes / LANES; ++h) {
        uint32_t places[LANES];
        uint32_t states[LANES];
        memcpy(places, &r->at[h].places, sizeof places);
        memcpy(states, &r->at[h].states, sizeof states);
        for (uint32_t i = 0; i < LANES; ++i) {
            const uint32_t lane = lane_of(h, i, b->lanes);
            b->done[lane] = b->done[lane] && places[i] <= r->sources[h].ends[i] && states[i] == TIT_ANS_INITIAL &&
                            largest[lane] <= LARGEST && largest_error[lane] <= LARGEST_ERROR;
        }
    }
}

/* Reads the fronts of all groups, and makes room for their samples. Without that, nothing is left. */
static titellus_status begin_photo(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                   tit_lane_batch *b) {
    b->rest = tit_guard_calloc(c->guard, 1U, sizeof *b->rest);
    if (b->rest == NULL) {
        return tit_guard_status(c->guard);
    }
    reader *r = &b->rest->reader;
    r->plan = plan;
    b->lanes = (b->count > LANES) ? (uint32_t)TIT_MOST_LANES : (uint32_t)LANES;
    tit_lane_stream fronts[TIT_MOST_LANES] = {{0}};
    uint32_t opened = 0;
    for (uint32_t i = 0; i < b->lanes; ++i) {
        b->colour_types[i] = 0;
        if (i < b->count && tit_lane_open(c, frame, plan, b->groups[i], &b->colour_types[i], &fronts[i])) {
            const tit_area a = tit_area_of_group(&frame->header, b->groups[i]);
            r->widths[i] = (uint16_t)a.width;
            r->heights[i] = (uint16_t)a.height;
            b->done[i] = true;
            opened += 1U;
            b->width = (a.width > b->width) ? a.width : b->width;
            b->height = (a.height > b->height) ? a.height : b->height;
        }
    }
    const titellus_status status = tit_guard_status(c->guard);
    if (opened == 0U || status != TITELLUS_OK) {
        return status;
    }
    for (uint32_t i = 0; i < b->lanes; ++i) {
        /* Lanes without a group read zeros into the void. */
        r->widths[i] = b->done[i] ? r->widths[i] : (uint16_t)b->width;
    }
    bool is_ready = reserve_samples(c->guard, plan, b, r);
    for (uint32_t h = 0; h < b->lanes / LANES; ++h) {
        r->sources[h].slots = plan->slots;
        r->sources[h].log_alphabet = plan->log_alphabet;
        tit_lane_stream half[LANES];
        for (uint32_t i = 0; i < LANES; ++i) {
            half[i] = fronts[lane_of(h, i, b->lanes)];
        }
        is_ready = is_ready && tit_lane_streams_join(c->guard, half, &r->sources[h], &r->at[h]);
    }
    if (!is_ready) {
        memset(b->done, 0, sizeof b->done);
        b->height = 0;
        return tit_guard_status(c->guard);
    }
    b->left = plan->channels * b->height;
    return TITELLUS_OK;
}

titellus_status tit_lanes_begin(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                tit_lane_batch *b) {
    memset(b->done, 0, sizeof b->done);
    b->lanes = LANES;
    b->samples = NULL;
    b->width = 0;
    b->height = 0;
    b->left = 0;
    b->rest = NULL;
    if (plan->levels != NULL) {
        return tit_levels_read(c, frame, plan, b);
    }
    if (plan->pairs != NULL) {
        return tit_pairs_read(c, frame, plan->pairs, b);
    }
    return (plan->sets != NULL) ? tit_set_lanes_read(c, frame, plan, b) : begin_photo(c, frame, plan, b);
}

titellus_status tit_lanes_go_on(tit_guard *guard, tit_lane_batch *b, uint32_t rows) {
    struct tit_lane_rest *rest = b->rest;
    while (rows > 0U && b->left > 0U) {
        const uint32_t end = (rows < b->height - rest->row) ? rest->row + rows : b->height;
        if (rest->row == 0U && !tit_guard_spend(guard, (uint64_t)b->width * b->height * b->lanes)) {
            return tit_guard_status(guard);
        }
        read_rows(&rest->reader, b, rest->channel, rest->row, end);
        rows -= end - rest->row;
        b->left -= end - rest->row;
        rest->channel += (end == b->height) ? 1U : 0U;
        rest->row = (end == b->height) ? 0U : end;
    }
    if (b->left == 0U) {
        check_lanes(&rest->reader, b);
    }
    return TITELLUS_OK;
}

titellus_status tit_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                               tit_lane_batch *b) {
    const titellus_status status = tit_lanes_begin(c, frame, plan, b);
    return (status == TITELLUS_OK && b->left > 0U) ? tit_lanes_go_on(c->guard, b, b->left) : status;
}

void tit_lanes_close(tit_guard *guard, tit_lane_batch *batch) {
    if (batch->samples != NULL) {
        tit_guard_free(guard, batch->samples - batch->lanes);
        batch->samples = NULL;
    }
    if (batch->rest != NULL) {
        for (uint32_t h = 0; h < HALVES; ++h) {
            tit_guard_free(guard, batch->rest->reader.sources[h].data);
        }
        tit_guard_free(guard, batch->rest);
        batch->rest = NULL;
    }
    tit_pairs_close(guard, batch->pairs);
}

#else

titellus_status tit_lane_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_lane_plan **plan) {
    (void)c;
    (void)frame;
    *plan = NULL;
    return TITELLUS_OK;
}

void tit_lane_plan_close(tit_guard *guard, tit_lane_plan *plan) {
    (void)guard;
    (void)plan;
}

/* Without a plan, these are not called. */
bool tit_lane_plan_suits(const tit_lane_plan *plan, uint32_t groups) {
    (void)plan;
    (void)groups;
    return false;
}

uint32_t tit_lane_plan_groups(const tit_lane_plan *plan, uint32_t groups, uint32_t threads) {
    (void)plan;
    (void)groups;
    (void)threads;
    return TIT_LANES;
}

titellus_status tit_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                               tit_lane_batch *batch) {
    (void)c;
    (void)frame;
    (void)plan;
    memset(batch->done, 0, sizeof batch->done);
    return TITELLUS_OK;
}

titellus_status tit_lanes_begin(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                tit_lane_batch *batch) {
    batch->left = 0;
    return tit_lanes_read(c, frame, plan, batch);
}

titellus_status tit_lanes_go_on(tit_guard *guard, tit_lane_batch *batch, uint32_t rows) {
    (void)guard;
    (void)batch;
    (void)rows;
    return TITELLUS_OK;
}

void tit_lanes_close(tit_guard *guard, tit_lane_batch *batch) {
    (void)guard;
    (void)batch;
}

#endif
