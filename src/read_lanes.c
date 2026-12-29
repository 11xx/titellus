#include "read_lanes.h"

#include "read_levels.h"
#include "read_numbers.h"
#include "read_pairs.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    ERROR_SHIFT = 6, /* where the levels stand in the number of a cell */
    BEFORE_SHIFT = 3,
    MOST_BEFORE = 7,
    MOST_SLOPES = 7,
    MOST_ERRORS = TIT_LANE_LEVELS - 1,
    GRADIENT = 1 << 15, /* in a leaf: predicted by the gradient */
    UNSET = UINT16_MAX,
    LARGEST = 510, /* samples up to this size keep all sums of the predictor within their bits */
    PARTS = 2, /* vectors for the errors of the four guesses, in pairs of 16 bits */
    MOST_ALONE = 3, /* groups of numbers that are read sooner one by one */
    MOST_ROUNDS_ALONE = 2,
};

/* A box of levels that lead to a node. Those of errors and slopes have a sign. */
typedef struct box {
    int8_t least[4]; /* of error, channel before, left slope and upper slope */
    int8_t most[4];
} box;

typedef enum axis {
    AXIS_ERROR = 0,
    AXIS_BEFORE,
    AXIS_LEFT_SLOPE,
    AXIS_UP_SLOPE,
} axis;

static int32_t axis_of(int16_t property) {
    switch (property) {
    case TIT_WEIGHTED_ERROR:
        return AXIS_ERROR;
    case TIT_BEFORE + 2:
        return AXIS_BEFORE;
    case TIT_LEFT_SLOPE:
        return AXIS_LEFT_SLOPE;
    case TIT_UP_SLOPE:
        return AXIS_UP_SLOPE;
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

/* Lists the limits of a tree in which only the four known properties are asked for. */
static bool find_limits(const tit_read_tree *tree, limit_list lists[3]) {
    static const uint32_t most[3] = {MOST_ERRORS, MOST_BEFORE, MOST_SLOPES};
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            const bool known =
                n->predictor == (uint8_t)TIT_PREDICT_WEIGHTED || n->predictor == (uint8_t)TIT_PREDICT_GRADIENT;
            if (!known || n->value != 0 || n->multiplier != 1U) {
                return false;
            }
            continue;
        }
        const int32_t a = axis_of(n->property);
        if (a < 0 || (a == AXIS_BEFORE && n->value < 0)) {
            return false;
        }
        const uint32_t list = (a > AXIS_BEFORE) ? 2U : (uint32_t)a;
        const int32_t limit = size_limit(n->value);
        if (!add_limit(&lists[list], (limit > INT16_MAX) ? INT16_MAX : limit, most[list])) {
            return false;
        }
    }
    return true;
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
    const int32_t first_slope = larger(smallest_size(b, AXIS_LEFT_SLOPE), smallest_size(b, AXIS_UP_SLOPE));
    const int32_t last_slope = larger(largest_size(b, AXIS_LEFT_SLOPE), largest_size(b, AXIS_UP_SLOPE));
    for (int32_t e = smallest_size(b, AXIS_ERROR); e <= largest_size(b, AXIS_ERROR); ++e) {
        for (int32_t k = b->least[AXIS_BEFORE]; k <= b->most[AXIS_BEFORE]; ++k) {
            uint16_t *cells = c->leaves + ((e << ERROR_SHIFT) | (k << BEFORE_SHIFT));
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
static bool fill_channel(tit_lane_channel *c, const tit_read_tree *tree, uint32_t log_alphabet, box *boxes) {
    limit_list lists[3] = {{{0}, 0}};
    if (!find_limits(tree, lists)) {
        return false;
    }
    memset(c->leaves, 0xFF, sizeof c->leaves);
    const int8_t errors = (int8_t)lists[0].count;
    const int8_t slopes = (int8_t)lists[2].count;
    boxes[0] = (box){.least = {(int8_t)-errors, 0, (int8_t)-slopes, (int8_t)-slopes},
                     .most = {errors, (int8_t)lists[1].count, slopes, slopes}};
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        const box here = boxes[i];
        bool is_empty = false;
        for (uint32_t k = 0; k < 4U; ++k) {
            is_empty = is_empty || here.least[k] > here.most[k];
        }
        if (n->property == TIT_READ_LEAF) {
            const uint32_t slots = n->next << log_alphabet;
            const uint32_t gradient = (n->predictor == (uint8_t)TIT_PREDICT_GRADIENT) ? (uint32_t)GRADIENT : 0U;
            if (!is_empty && (slots >= (uint32_t)GRADIENT || !fill_box(c, &here, (uint16_t)(slots | gradient)))) {
                return false;
            }
            continue;
        }
        const int32_t a = axis_of(n->property);
        const int32_t size = size_limit(n->value);
        const uint32_t limit = find_limit(&lists[(a > AXIS_BEFORE) ? 2 : a], (size > INT16_MAX) ? INT16_MAX : size);
        const int32_t level = (n->value >= 0) ? (int32_t)limit : -1 - (int32_t)limit;
        box *above = &boxes[n->next];
        box *below = above + 1;
        *above = *below = here;
        above->least[a] = (int8_t)larger(level + 1, here.least[a]);
        below->most[a] = (int8_t)-larger(-level, -here.most[a]);
    }
    for (uint32_t i = 0; i < MOST_ERRORS; ++i) {
        const uint32_t error = (i < lists[0].count) ? (uint32_t)lists[0].of[i] : (uint32_t)INT16_MAX;
        const uint32_t slope = (i < lists[2].count) ? (uint32_t)lists[2].of[i] : (uint32_t)INT16_MAX;
        for (uint32_t lane = 0; lane < LANES; ++lane) {
            c->limits[i][lane] = (int32_t)(slope << 16U | error);
        }
    }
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
    const uint32_t odd = 1U << TIT_CHANNEL | 1U << TIT_WEIGHTED_ERROR | 1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE;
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
        p->slots = tit_guard_calloc(c->guard, (size_t)coding->codes.count << p->log_alphabet, sizeof *p->slots);
    }
    bool fits = false;
    if (p != NULL && p->slots != NULL && pruned.nodes != NULL && boxes != NULL) {
        fits = pack_codes(&coding->codes, p);
        for (uint32_t i = 0; i < p->channels && fits; ++i) {
            tit_tree_prune(&coding->tree, i, 0U, &pruned);
            fits = tit_guard_spend(c->guard, pruned.count) && fill_channel(&p->of[i], &pruned, p->log_alphabet, boxes);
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
    }
    if (status == TITELLUS_OK && *plan == NULL && parts.levels == NULL && parts.pairs == NULL) {
        status = tit_number_plan_open(c, frame, &parts.numbers);
    }
    const bool is_other = parts.numbers != NULL || parts.levels != NULL || parts.pairs != NULL;
    return (status == TITELLUS_OK && is_other) ? wrap_plan(c->guard, &parts, plan) : status;
}

void tit_lane_plan_close(tit_guard *guard, tit_lane_plan *plan) {
    if (plan != NULL) {
        tit_number_plan_close(guard, plan->numbers);
        tit_level_plan_close(guard, plan->levels);
        tit_pairs_plan_close(guard, plan->pairs);
        tit_guard_free(guard, plan->slots);
        tit_guard_free(guard, plan);
    }
}

typedef struct reader {
    tit_lane_source source;
    tit_lane_state at; /* outside is not zero after a sample was larger than LARGEST */
    uint32_t widths[LANES];
    uint32_t heights[LANES];
    const tit_lane_plan *plan;
    int16_t *errors; /* of the row above, in eighths; the row being read takes their place */
    uint16_t *parts; /* the same for the four guesses that are weighed */
    uint8_t *before; /* levels of the channel before for the row being read, moved to their place in a cell */
} reader;

/* The sample to the left and those above, in eighths, and what is known of their errors. */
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
    __m256i parts_left[PARTS];
    __m256i parts_up[PARTS];
    __m256i parts_before[PARTS]; /* sums of the last step */
} near_lanes;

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
    __m256i pairs[PARTS];
    __m256i sum;
    __m256i quotient;
} guess_weights;

TIT_LANE_INLINE guess_weights find_weights(const __m256i errors[PARTS]) {
    const __m256i low = _mm256_set1_epi32(0xFFFF);
    const __m256i one = _mm256_set1_epi16(1);
    const __m256i least = _mm256_set1_epi16(32);
    const __m256i sizes0 = _mm256_or_si256(_mm256_add_epi16(errors[0], one), least);
    const __m256i sizes1 = _mm256_or_si256(_mm256_add_epi16(errors[1], one), least);
    const __m256i w0 = weights_of(_mm256_and_si256(errors[0], low), _mm256_and_si256(sizes0, low));
    const __m256i w1 = weights_of(_mm256_srli_epi32(errors[0], 16), _mm256_srli_epi32(sizes0, 16));
    const __m256i w2 = weights_of(_mm256_and_si256(errors[1], low), _mm256_and_si256(sizes1, low));
    const __m256i w3 = weights_of(_mm256_srli_epi32(errors[1], 16), _mm256_srli_epi32(sizes1, 16));
    const __m256i sum = _mm256_add_epi32(_mm256_add_epi32(w0, w1), _mm256_add_epi32(w2, w3));
    /* Without the second highest bit, a conversion cannot round up to the next power of two. */
    const __m256i shift = logarithm_above(_mm256_andnot_si256(_mm256_srli_epi32(sum, 1), sum), 4);
    guess_weights w;
    w.pairs[0] = _mm256_or_si256(_mm256_srlv_epi32(w0, shift), _mm256_slli_epi32(_mm256_srlv_epi32(w1, shift), 16));
    w.pairs[1] = _mm256_or_si256(_mm256_srlv_epi32(w2, shift), _mm256_slli_epi32(_mm256_srlv_epi32(w3, shift), 16));
    w.sum = _mm256_madd_epi16(_mm256_add_epi16(w.pairs[0], w.pairs[1]), one);
    w.quotient = divide(w.sum);
    return w;
}

/* The mean of pairs of guesses. */
TIT_LANE_INLINE __m256i weigh_lanes(const __m256i guesses[PARTS], const guess_weights *w) {
    __m256i total =
        _mm256_add_epi32(_mm256_madd_epi16(guesses[0], w->pairs[0]), _mm256_madd_epi16(guesses[1], w->pairs[1]));
    total = _mm256_add_epi32(total, _mm256_sub_epi32(_mm256_srli_epi32(w->sum, 1), _mm256_set1_epi32(1)));
    const __m256i even = _mm256_mul_epi32(total, w->quotient);
    const __m256i odd = _mm256_mul_epi32(_mm256_srli_epi64(total, 32), _mm256_srli_epi64(w->quotient, 32));
    return _mm256_blend_epi32(_mm256_srli_epi64(even, 24), _mm256_slli_epi64(odd, 8), 0xAA);
}

/* The rows that a step looks at, at its own column. */
typedef struct step_rows {
    int16_t *here;
    const int16_t *up;
    const int16_t *above; /* the row over that one */
} step_rows;

/* What is known about a row before it is read. */
typedef struct row_kind {
    uint32_t lanes; /* that lie side by side in memory: LANES, or twice as many */
    bool is_top; /* nothing stands above */
    bool has_before;
} row_kind;

/* -1 in each pair of 16 bits that is larger than the limit. */
TIT_LANE_INLINE __m256i exceeds(__m256i sizes, const int32_t *limit) {
    return _mm256_cmpgt_epi16(sizes, _mm256_loadu_si256((const __m256i *)(const void *)limit));
}

/* Which leaf each lane comes to. Slopes and errors are counted together. */
TIT_LANE_INLINE __m256i find_leaves(const tit_lane_channel *c, __m256i error, __m256i slope, const uint8_t *before,
                                    bool has_before) {
    const __m256i sizes = tit_pair(_mm256_min_epi32(error, _mm256_set1_epi32(INT16_MAX)), slope);
    __m256i sums[3];
    for (uint32_t i = 0; i < 3U; ++i) { /* apart, so that no sum has to wait for more than five others */
        const int32_t (*limits)[LANES] = c->limits + (size_t)i * 5U;
        sums[i] = exceeds(sizes, limits[0]);
        for (uint32_t k = 1; k < 5U; ++k) {
            sums[i] = _mm256_add_epi16(sums[i], exceeds(sizes, limits[k]));
        }
    }
    const __m256i levels = _mm256_abs_epi16(_mm256_add_epi16(_mm256_add_epi16(sums[0], sums[1]), sums[2]));
    __m256i cells = _mm256_madd_epi16(levels, _mm256_set1_epi32(1 << 16 | 1 << ERROR_SHIFT));
    if (has_before) {
        cells = _mm256_add_epi32(cells, _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(const void *)before)));
    }
    return tit_look_up(c->leaves, cells, sizeof *c->leaves);
}

/* Keeps how far each of the four guesses missed the samples. */
TIT_LANE_INLINE void note_parts(near_lanes *n, const __m256i guesses[PARTS], __m256i eighths, __m256i *parts) {
    const __m256i samples = tit_pair(eighths, eighths);
    for (uint32_t i = 0; i < PARTS; ++i) {
        const __m256i size = _mm256_abs_epi16(_mm256_sub_epi16(guesses[i], samples));
        n->parts_left[i] = _mm256_srli_epi16(_mm256_add_epi16(size, _mm256_set1_epi16(3)), 3);
        _mm256_storeu_si256(parts + i, n->parts_left[i]);
    }
}

/* What the parts of a step hand on to each other. */
typedef struct step_work {
    __m256i up_right;
    __m256i above;
    __m256i error_right;
    __m256i size_right;
    __m256i next_up;
    __m256i next_error;
    guess_weights weights;
    __m256i sums[PARTS];
    __m256i leaves;
    __m256i numbers;
} step_work;

/*
 * A step reads one sample of every lane, in column x. The processor looks ahead by less than a step, so its parts are
 * laid out to have weights and codes, which both take long and do not need each other, worked out at the same time.
 * is_last tells which lanes are in their last column, if any can be.
 */
TIT_LANE_INLINE void start_step(reader *r, near_lanes *n, step_rows rows, uint32_t x, row_kind kind, bool is_first,
                                bool may_end, __m256i is_last, step_work *w) {
    const __m256i *parts = (const __m256i *)(const void *)(r->parts + (size_t)x * LANES * 4U);
    __m256i sums[PARTS];
    for (uint32_t i = 0; i < PARTS; ++i) {
        const __m256i next = _mm256_loadu_si256(parts + PARTS + i);
        const __m256i here = _mm256_add_epi16(n->parts_up[i], n->parts_left[i]);
        const __m256i right = may_end ? _mm256_blendv_epi8(next, here, is_last) : next;
        sums[i] = _mm256_add_epi16(_mm256_add_epi16(here, is_first ? here : n->parts_before[i]), right);
        n->parts_before[i] = here;
        n->parts_up[i] = next;
    }
    if (kind.is_top) {
        n->up = n->corner = w->up_right = w->above = n->left;
    } else {
        w->up_right = _mm256_slli_epi32(tit_load_lanes(rows.up + (size_t)(x + 1U) * kind.lanes), 3);
        w->above = _mm256_slli_epi32(tit_load_lanes(rows.above + (size_t)x * kind.lanes), 3);
    }
    w->error_right = tit_load_lanes(r->errors + (size_t)(x + 1U) * LANES);
    if (is_first) {
        n->error_corner = n->error_up;
        n->size_corner = n->size_up;
        if (!kind.is_top) {
            n->left = n->corner = n->up;
        }
    }
    w->next_up = w->up_right;
    w->next_error = w->error_right;
    if (may_end) {
        w->up_right = _mm256_blendv_epi8(w->up_right, n->up, is_last);
        w->error_right = _mm256_blendv_epi8(w->error_right, n->error_up, is_last);
    }
    w->size_right = _mm256_abs_epi32(w->error_right);
    w->sums[0] = sums[0];
    w->sums[1] = sums[1];
}

TIT_LANE_INLINE void find_step_leaves(const reader *r, const tit_lane_channel *c, const near_lanes *n, uint32_t x,
                                      row_kind kind, step_work *w) {
    const __m256i left_slope = _mm256_sub_epi32(n->left, n->corner);
    const __m256i up_slope = _mm256_sub_epi32(n->corner, n->up);
    const __m256i slope =
        _mm256_srli_epi32(_mm256_max_epi32(_mm256_abs_epi32(left_slope), _mm256_abs_epi32(up_slope)), 3);
    const __m256i error_size =
        _mm256_max_epi32(_mm256_max_epi32(n->size_up, w->size_right), _mm256_max_epi32(n->size_corner, n->size_left));
    w->leaves = find_leaves(c, error_size, slope, r->before + (size_t)x * kind.lanes, kind.has_before);
}

TIT_LANE_INLINE void read_step(reader *r, step_work *w) {
    const __m256i codes = _mm256_and_si256(w->leaves, _mm256_set1_epi32(GRADIENT - 1));
    w->numbers = tit_next_numbers(&r->source, &r->at, codes, 0U);
}

TIT_LANE_INLINE void end_step(reader *r, near_lanes *n, step_rows rows, uint32_t x, row_kind kind, bool may_end,
                              const step_work *w) {
    const __m256i sign = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_and_si256(w->numbers, _mm256_set1_epi32(1)));
    const __m256i rest = _mm256_xor_si256(_mm256_srli_epi32(w->numbers, 1), sign);

    const __m256i both = _mm256_add_epi32(n->error_up, n->error_left);
    const __m256i corners = _mm256_add_epi32(n->error_up, n->error_corner);
    const __m256i guess0 = _mm256_sub_epi32(_mm256_add_epi32(n->left, w->up_right), n->up);
    const __m256i guess1 = _mm256_sub_epi32(n->up, _mm256_srai_epi32(_mm256_add_epi32(both, w->error_right), 3));
    const __m256i guess2 = _mm256_sub_epi32(n->left, _mm256_srai_epi32(_mm256_add_epi32(n->error_left, corners), 3));
    const __m256i down = _mm256_sub_epi32(w->above, n->up);
    const __m256i across = _mm256_sub_epi32(n->corner, n->left);
    const __m256i slopes =
        _mm256_add_epi32(_mm256_add_epi32(down, down), _mm256_add_epi32(across, _mm256_slli_epi32(across, 2)));
    const __m256i third = _mm256_add_epi32(_mm256_add_epi32(corners, w->error_right), slopes);
    const __m256i guess3 = _mm256_sub_epi32(n->up, _mm256_srai_epi32(third, 3));
    const __m256i guesses[PARTS] = {tit_pair(guess0, guess1), tit_pair(guess2, guess3)};

    __m256i guess = weigh_lanes(guesses, &w->weights);
    const __m256i signs =
        _mm256_or_si256(_mm256_xor_si256(n->error_up, n->error_left), _mm256_xor_si256(n->error_up, n->error_corner));
    const __m256i alike = _mm256_cmpgt_epi32(signs, _mm256_setzero_si256());
    const __m256i low = _mm256_min_epi32(n->left, n->up);
    const __m256i high = _mm256_max_epi32(n->left, n->up);
    const __m256i kept = _mm256_max_epi32(_mm256_min_epi32(guess, _mm256_max_epi32(high, w->up_right)),
                                          _mm256_min_epi32(low, w->up_right));
    guess = _mm256_blendv_epi8(kept, guess, alike);

    /* The highest bit of a leaf's 16 chooses between the weighted guess and the gradient. */
    const __m256i sloped = _mm256_sub_epi32(_mm256_add_epi32(n->left, n->up), n->corner);
    const __m256i gradient = _mm256_max_epi32(_mm256_min_epi32(sloped, high), low);
    const __m256i chosen = _mm256_castps_si256(
        _mm256_blendv_ps(_mm256_castsi256_ps(_mm256_add_epi32(guess, _mm256_set1_epi32(3))),
                         _mm256_castsi256_ps(gradient), _mm256_castsi256_ps(_mm256_slli_epi32(w->leaves, 16))));
    const __m256i sample = _mm256_add_epi32(_mm256_srai_epi32(chosen, 3), rest);
    r->at.outside =
        _mm256_or_si256(r->at.outside, _mm256_cmpgt_epi32(_mm256_abs_epi32(sample), _mm256_set1_epi32(LARGEST)));
    tit_store_lanes(rows.here + (size_t)x * kind.lanes, sample);

    const __m256i eighths = _mm256_slli_epi32(sample, 3);
    const __m256i error = _mm256_sub_epi32(guess, eighths);
    tit_store_lanes(r->errors + (size_t)x * LANES, error);
    note_parts(n, guesses, eighths, (__m256i *)(void *)(r->parts + (size_t)x * LANES * 4U));
    n->corner = n->up;
    n->up = w->next_up;
    n->left = eighths;
    n->error_corner = n->error_up;
    n->size_corner = n->size_up;
    n->error_up = w->next_error;
    n->size_up = may_end ? _mm256_abs_epi32(w->next_error) : w->size_right;
    n->error_left = error;
    n->size_left = _mm256_abs_epi32(error);
}

/* What is at hand in a row of eight lanes. */
typedef struct half_row {
    reader r; /* a copy that nothing else points to */
    near_lanes near;
    step_rows rows;
    __m256i widths;
    tit_lane_state kept; /* where lanes stood behind their last column */
} half_row;

TIT_LANE_INLINE void begin_half(half_row *h, const reader *all, step_rows rows, uint32_t half, row_kind kind) {
    const uint32_t first = half * LANES;
    h->r = *all;
    h->r.before += first;
    h->rows = (step_rows){rows.here + first, rows.up + first, rows.above + first};
    h->widths = _mm256_loadu_si256((const __m256i *)(const void *)all->widths);
    h->kept = all->at;
    memset(&h->near, 0, sizeof h->near);
    if (!kind.is_top) {
        h->near.up = _mm256_slli_epi32(tit_load_lanes(h->rows.up), 3);
    }
    h->near.error_up = tit_load_lanes(h->r.errors);
    h->near.size_up = _mm256_abs_epi32(h->near.error_up);
    for (uint32_t i = 0; i < PARTS; ++i) {
        h->near.parts_up[i] = _mm256_loadu_si256((const __m256i *)(const void *)h->r.parts + i);
    }
}

/* A step of all halves, in the first column or in one that may be the last of some lanes, or in between. */
TIT_LANE_INLINE void step(half_row h[], uint32_t halves, const tit_lane_channel *c, uint32_t x, row_kind kind,
                          bool is_first, bool may_end) {
    step_work w[TIT_MOST_LANES / LANES];
    __m256i is_last[TIT_MOST_LANES / LANES];
#pragma GCC unroll 2
    for (uint32_t i = 0; i < halves; ++i) {
        is_last[i] = _mm256_cmpeq_epi32(h[i].widths, _mm256_set1_epi32((int32_t)x + 1));
        start_step(&h[i].r, &h[i].near, h[i].rows, x, kind, is_first, may_end, is_last[i], &w[i]);
    }
#pragma GCC unroll 2
    for (uint32_t i = 0; i < halves; ++i) {
        find_step_leaves(&h[i].r, c, &h[i].near, x, kind, &w[i]);
        w[i].weights = find_weights(w[i].sums);
    }
#pragma GCC unroll 2
    for (uint32_t i = 0; i < halves; ++i) {
        read_step(&h[i].r, &w[i]);
    }
#pragma GCC unroll 2
    for (uint32_t i = 0; i < halves; ++i) {
        end_step(&h[i].r, &h[i].near, h[i].rows, x, kind, may_end, &w[i]);
        if (may_end) {
            tit_keep_lanes(&h[i].kept, &h[i].r.at, is_last[i]);
        }
    }
}

/*
 * Reads a row, of sixteen lanes in two halves that take turns: each number has to wait for the one before it, and
 * while one half waits, the processor works on the other one.
 */
TIT_LANE_INLINE void read_row(reader *all, const tit_lane_channel *c, step_rows rows, uint32_t narrowest,
                              uint32_t widest, row_kind kind) {
    const uint32_t halves = kind.lanes / LANES;
    half_row h[TIT_MOST_LANES / LANES];
    for (uint32_t i = 0; i < halves; ++i) {
        begin_half(&h[i], &all[i], rows, i, kind);
    }
    step(h, halves, c, 0U, kind, true, true);
    uint32_t x = 1;
    for (; x + 1U < narrowest; ++x) {
        step(h, halves, c, x, kind, false, false);
    }
    for (; x < widest; ++x) {
        step(h, halves, c, x, kind, false, true);
    }
    for (uint32_t i = 0; i < halves; ++i) {
        all[i].at = h[i].kept;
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
        levels = _mm256_slli_epi16(levels, BEFORE_SHIFT);
        const __m256i packed = _mm256_permute4x64_epi64(_mm256_packus_epi16(levels, levels), 0x08);
        _mm_storeu_si128((__m128i *)(void *)(to + x), _mm256_castsi256_si128(packed));
    }
}

/* These are compiled for each kind of row, so that the many steps in between ask for nothing. */
TIT_AVX2 static __attribute__((noinline)) void read_top_row(reader *r, const tit_lane_channel *c, step_rows rows,
                                                            uint32_t narrowest, uint32_t widest, uint32_t lanes) {
    if (lanes == LANES) {
        read_row(r, c, rows, narrowest, widest, (row_kind){.lanes = LANES, .is_top = true, .has_before = true});
    } else {
        read_row(r, c, rows, narrowest, widest,
                 (row_kind){.lanes = TIT_MOST_LANES, .is_top = true, .has_before = true});
    }
}

TIT_AVX2 static __attribute__((noinline)) void read_row_alone(reader *r, const tit_lane_channel *c, step_rows rows,
                                                              uint32_t narrowest, uint32_t widest) {
    read_row(r, c, rows, narrowest, widest, (row_kind){.lanes = LANES});
}

TIT_AVX2 static __attribute__((noinline)) void read_row_behind(reader *r, const tit_lane_channel *c, step_rows rows,
                                                               uint32_t narrowest, uint32_t widest) {
    read_row(r, c, rows, narrowest, widest, (row_kind){.lanes = LANES, .has_before = true});
}

TIT_AVX2 static __attribute__((noinline)) void read_halves_alone(reader *r, const tit_lane_channel *c, step_rows rows,
                                                                 uint32_t narrowest, uint32_t widest) {
    read_row(r, c, rows, narrowest, widest, (row_kind){.lanes = TIT_MOST_LANES});
}

TIT_AVX2 static __attribute__((noinline)) void read_halves_behind(reader *r, const tit_lane_channel *c, step_rows rows,
                                                                  uint32_t narrowest, uint32_t widest) {
    read_row(r, c, rows, narrowest, widest, (row_kind){.lanes = TIT_MOST_LANES, .has_before = true});
}

TIT_AVX2 static titellus_status read_channels(tit_guard *guard, reader readers[TIT_MOST_LANES / LANES],
                                              tit_lane_batch *b) {
    const tit_lane_plan *plan = readers[0].plan;
    const uint32_t halves = b->lanes / LANES;
    uint32_t narrowest = b->width;
    for (uint32_t i = 0; i < b->lanes; ++i) {
        const uint32_t width = readers[i / LANES].widths[i % LANES];
        narrowest = (width < narrowest) ? width : narrowest;
    }
    for (uint32_t c = 0; c < plan->channels; ++c) {
        const tit_lane_channel *channel = &plan->of[c];
        const bool has_before = channel->before_count > 0U && c > 0U;
        for (uint32_t i = 0; i < halves; ++i) {
            memset(readers[i].errors, 0, (size_t)(b->width + 1U) * LANES * sizeof *readers[i].errors);
            memset(readers[i].parts, 0, (size_t)(b->width + 1U) * LANES * 4U * sizeof *readers[i].parts);
        }
        memset(readers[0].before, 0, (size_t)(b->width + 2U) * b->lanes);
        if (!tit_guard_spend(guard, (uint64_t)b->width * b->height * b->lanes)) {
            return tit_guard_status(guard);
        }
        for (uint32_t y = 0; y < b->height; ++y) {
            int16_t *here = b->samples + c * b->channel + y * b->row;
            const step_rows rows = {here, here - ((y > 0U) ? b->row : 0U), here - ((y < 2U) ? y : 2U) * b->row};
            if (has_before) {
                const int16_t *row = here - b->channel;
                find_before(channel, row, (y > 0U) ? row - b->row : NULL, b->width, b->lanes, readers[0].before);
            }
            const tit_lane_state starts[] = {readers[0].at, readers[1].at};
            if (y == 0U) {
                read_top_row(readers, channel, rows, narrowest, b->width, b->lanes);
            } else if (halves == 1U) {
                (has_before ? read_row_behind : read_row_alone)(readers, channel, rows, narrowest, b->width);
            } else {
                (has_before ? read_halves_behind : read_halves_alone)(readers, channel, rows, narrowest, b->width);
            }
            /* Groups that are lower than the others wait for the next channel. */
            for (uint32_t i = 0; i < halves; ++i) {
                const __m256i heights = _mm256_loadu_si256((const __m256i *)(const void *)readers[i].heights);
                const tit_lane_state now = readers[i].at;
                readers[i].at = starts[i];
                tit_keep_lanes(&readers[i].at, &now, _mm256_cmpgt_epi32(heights, _mm256_set1_epi32((int32_t)y)));
            }
        }
    }
    return TITELLUS_OK;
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
                      (plan->levels != NULL || are_weights_known(&part->weights));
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

static bool reserve_samples(tit_guard *guard, const tit_lane_plan *plan, tit_lane_batch *b,
                            reader readers[TIT_MOST_LANES / LANES]) {
    enum { MORE_ROWS = 6 }; /* one for errors, four for parts, and one that has room for levels of all lanes */
    int16_t *rows = tit_lane_reserve(guard, b, plan->channels, MORE_ROWS);
    const uint32_t halves = b->lanes / LANES;
    for (uint32_t i = 0; rows != NULL && i < halves; ++i) {
        readers[i].errors = rows + i * (b->row / halves);
        readers[i].parts = (uint16_t *)rows + b->row + i * (4U * b->row / halves);
        readers[i].before = (uint8_t *)(rows + (MORE_ROWS - 1U) * b->row);
    }
    return rows != NULL;
}

bool tit_lane_plan_suits(const tit_lane_plan *plan, uint32_t groups) {
    return plan->numbers == NULL || groups > MOST_ALONE;
}

uint32_t tit_lane_plan_groups(const tit_lane_plan *plan, uint32_t groups, uint32_t threads) {
    /* When threads would wait for a few batches, they had better read single groups: that takes a quarter as long. */
    if (plan->numbers != NULL && tit_divide_up(groups, TIT_LANES) < threads &&
        tit_divide_up(groups, threads) <= MOST_ROUNDS_ALONE) {
        return 1U;
    }
    /* Twice the lanes take little longer than one half, of pairs next to nothing, but they leave less for threads. */
    const uint32_t rounds = tit_divide_up(tit_divide_up(groups, TIT_LANES), threads);
    const uint32_t wide_rounds = tit_divide_up(tit_divide_up(groups, TIT_MOST_LANES), threads);
    return (plan->pairs != NULL || wide_rounds < rounds) ? TIT_MOST_LANES : TIT_LANES;
}

/* Marks the lanes whose streams fit what they were read as. */
static void check_lanes(const reader *r, bool done[LANES]) {
    uint32_t places[LANES];
    uint32_t outside[LANES];
    uint32_t states[LANES];
    memcpy(places, &r->at.places, sizeof places);
    memcpy(outside, &r->at.outside, sizeof outside);
    memcpy(states, &r->at.states, sizeof states);
    for (uint32_t i = 0; i < LANES; ++i) {
        done[i] = done[i] && places[i] <= r->source.ends[i] && outside[i] == 0U && states[i] == TIT_ANS_INITIAL;
    }
}

titellus_status tit_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                               tit_lane_batch *b) {
    memset(b->done, 0, sizeof b->done);
    b->lanes = LANES;
    b->samples = NULL;
    b->width = 0;
    b->height = 0;
    if (plan->numbers != NULL) {
        return tit_numbers_read(c, frame, plan->numbers, b);
    }
    if (plan->levels != NULL) {
        return tit_levels_read(c, frame, plan, b);
    }
    if (plan->pairs != NULL) {
        return tit_pairs_read(c, frame, plan->pairs, b);
    }
    reader readers[TIT_MOST_LANES / LANES];
    memset(readers, 0, sizeof readers);
    b->lanes = (b->count > LANES) ? (uint32_t)TIT_MOST_LANES : (uint32_t)LANES;
    const uint32_t halves = b->lanes / LANES;
    tit_lane_stream fronts[TIT_MOST_LANES] = {{0}};
    uint32_t opened = 0;
    for (uint32_t i = 0; i < b->lanes; ++i) {
        reader *r = &readers[i / LANES];
        b->colour_types[i] = 0;
        if (i < b->count && tit_lane_open(c, frame, plan, b->groups[i], &b->colour_types[i], &fronts[i])) {
            const tit_area a = tit_area_of_group(&frame->header, b->groups[i]);
            r->widths[i % LANES] = a.width;
            r->heights[i % LANES] = a.height;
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
        uint32_t *width = &readers[i / LANES].widths[i % LANES];
        *width = b->done[i] ? *width : b->width; /* lanes without a group read zeros into the void */
    }
    bool is_ready = reserve_samples(c->guard, plan, b, readers);
    for (uint32_t i = 0; i < halves; ++i) {
        readers[i].plan = plan;
        readers[i].source.slots = plan->slots;
        readers[i].source.log_alphabet = plan->log_alphabet;
        is_ready =
            is_ready && tit_lane_streams_join(c->guard, fronts + (size_t)i * LANES, &readers[i].source, &readers[i].at);
    }
    titellus_status result = is_ready ? read_channels(c->guard, readers, b) : tit_guard_status(c->guard);
    if (!is_ready) {
        memset(b->done, 0, sizeof b->done);
        b->height = 0;
    }
    for (uint32_t i = 0; i < halves; ++i) {
        check_lanes(&readers[i], b->done + (size_t)i * LANES);
        tit_guard_free(c->guard, readers[i].source.data);
    }
    return result;
}

void tit_lanes_close(tit_guard *guard, tit_lane_batch *batch) {
    if (batch->samples != NULL) {
        tit_guard_free(guard, batch->samples - batch->lanes);
        batch->samples = NULL;
    }
    for (uint32_t i = 0; i < TIT_MOST_LANES / LANES; ++i) {
        tit_lane_numbers *n = &batch->numbers[i];
        tit_guard_free(guard, (n->samples != NULL) ? n->samples - LANES : NULL);
        tit_guard_free(guard, (n->palettes != NULL) ? n->palettes - LANES : NULL);
        *n = (tit_lane_numbers){0};
    }
    for (uint32_t i = 0; i < TIT_MOST_LANES; ++i) {
        tit_guard_free(guard, batch->colours[i].places);
        batch->colours[i].places = NULL;
    }
    tit_guard_free(guard, batch->tints);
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

void tit_lanes_close(tit_guard *guard, tit_lane_batch *batch) {
    (void)guard;
    (void)batch;
}

#endif
