#include "read_set_lanes.h"

#include "read_leaf_parts.h"
#include "read_leaf_sets.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    SAMPLE = TIT_SET_SAMPLE,
    REACH = TIT_SET_REACH,
    HERE_AXES = 5, /* values that wait for the sample to the left, without the weighted error, */
    PLAIN_AXES = HERE_AXES + 4, /* and those of the row above */
    MOST_AXES = PLAIN_AXES + 2 * TIT_SET_BEFORE,
    /* An answer: the predictor, then how many low bits of a number stand in its token, and above them the offset. */
    PREDICTOR_BITS = 4,
    LOW_BITS = 4,
    OFFSET_SHIFT = PREDICTOR_BITS + LOW_BITS,
    MOST_OFFSET = 1 << 15,
    SIMPLE = (1 << (TIT_PREDICT_GRADIENT + 1)) - 1, /* the first six predictors */
    MOST_BEFORE = 2, /* earlier channels that loops of their own are made for */
    CANCEL_ROWS = 64,
};

typedef struct leaf_answer {
    uint32_t first; /* where the slots of its code start */
    int32_t told; /* the rest of the answer */
} leaf_answer;

typedef struct set_channel {
    tit_leaf_sets *sets; /* or null when there are */
    tit_leaf_parts *parts;
    leaf_answer *answers;
} set_channel;

/* What stands in the tables of either kind. */
typedef struct channel_view {
    const uint16_t (*levels)[TIT_SET_LIST];
    const uint64_t *sets;
    const leaf_answer *answers;
    const tit_leaf_parts *parts; /* or null */
} channel_view;

struct tit_set_plan {
    uint32_t first; /* the streams that it is for, both within */
    uint32_t last;
    uint32_t channels;
    uint32_t log_alphabet;
    tit_lane_slot *slots;
    set_channel of[TIT_LANE_CHANNELS];
};

/* Packs what the leaves say for lanes. answers stays null when they cannot add it. */
static titellus_status pack_answers(tit_guard *guard, set_channel *c, const tit_codes *codes,
                                    const tit_read_tree *tree) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF && (n->value < -MOST_OFFSET || n->value > MOST_OFFSET)) {
            return TITELLUS_OK;
        }
    }
    const tit_leaf_answer *from = (c->parts != NULL) ? c->parts->answers : c->sets->answers;
    const uint32_t count = (c->parts != NULL) ? c->parts->tables * TIT_PART_ANSWERS : (tree->count + 1U) / 2U;
    c->answers = tit_guard_alloc(guard, count, sizeof *c->answers);
    for (uint32_t i = 0; c->answers != NULL && i < count; ++i) {
        const uint32_t low = codes->configs[from[i].code].lsb;
        c->answers[i].first = from[i].first;
        c->answers[i].told =
            from[i].offset * (1 << OFFSET_SHIFT) + (int32_t)(low << PREDICTOR_BITS | from[i].predictor);
    }
    return tit_guard_status(guard);
}

/* Narrows a range of streams, both ends within, to one for which a tree always says the same. */
static void narrow_streams(const tit_read_tree *tree, uint32_t *first, uint32_t *last) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_STREAM && n->value >= (int64_t)*first && n->value < (int64_t)*last) {
            const uint32_t cut = (uint32_t)n->value;
            if (cut - *first + 1U >= *last - cut) {
                *last = cut;
            } else {
                *first = cut + 1U;
            }
        }
    }
}

static titellus_status open_channel(tit_guard *guard, const tit_coding *coding, uint32_t channel, uint32_t stream,
                                    tit_read_tree *pruned, set_channel *c, bool *fits) {
    tit_tree_prune(&coding->tree, channel, stream, pruned);
    *fits = false;
    if ((pruned->predictors & ~(uint32_t)SIMPLE) != 0U || tit_tree_uses_weighted(pruned) ||
        !tit_guard_spend(guard, pruned->count)) {
        return tit_guard_status(guard);
    }
    const uint32_t earlier = (pruned->earlier < channel) ? pruned->earlier : channel;
    tit_questions *questions;
    titellus_status status = tit_questions_open(guard, pruned, earlier, &questions);
    if (questions == NULL) {
        return status;
    }
    status = tit_leaf_sets_open(guard, questions, coding->codes.log_alphabet, &c->sets);
    if (status == TITELLUS_OK && c->sets == NULL) {
        status = tit_leaf_parts_open(guard, questions, coding->codes.log_alphabet, &c->parts);
    }
    tit_questions_close(guard, questions);
    if (status == TITELLUS_OK && (c->sets != NULL || c->parts != NULL)) {
        status = pack_answers(guard, c, &coding->codes, pruned);
    }
    *fits = c->answers != NULL;
    return status;
}

titellus_status tit_set_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_set_plan **plan) {
    const tit_coding *coding = frame->coding;
    const tit_codes *codes = &coding->codes;
    *plan = NULL;
    uint32_t first = tit_frame_group_stream(&frame->header, 0U);
    const uint32_t groups = tit_frame_groups(&frame->header);
    uint32_t last = first + groups - 1U;
    narrow_streams(&coding->tree, &first, &last);
    if (codes->prefix || codes->copies || coding->tree.count < 2U || first == last ||
        last - first + 1U < groups - groups / 4U) { /* many lanes would stay empty */
        return TITELLUS_OK;
    }
    tit_set_plan *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    tit_read_tree pruned = {.nodes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *pruned.nodes)};
    bool fits = p != NULL && pruned.nodes != NULL;
    if (fits) {
        p->first = first;
        p->last = last;
        p->channels = tit_plane_count(&c->kinds);
        p->log_alphabet = codes->log_alphabet;
        p->slots = tit_guard_calloc(c->guard, (size_t)codes->count << codes->log_alphabet, sizeof *p->slots);
        fits = p->slots != NULL;
    }
    for (uint32_t i = 0; fits && i < codes->count; ++i) {
        fits = tit_lane_pack_code(codes, i, false, p->slots);
    }
    for (uint32_t i = 0; fits && i < p->channels; ++i) {
        const titellus_status status = open_channel(c->guard, coding, i, first, &pruned, &p->of[i], &fits);
        fits = fits && status == TITELLUS_OK;
    }
    tit_guard_free(c->guard, pruned.nodes);
    if (!fits) {
        tit_set_plan_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    *plan = p;
    return TITELLUS_OK;
}

void tit_set_plan_close(tit_guard *guard, tit_set_plan *plan) {
    if (plan != NULL) {
        for (uint32_t i = 0; i < TIT_LANE_CHANNELS; ++i) {
            tit_leaf_sets_close(guard, plan->of[i].sets);
            tit_leaf_parts_close(guard, plan->of[i].parts);
            tit_guard_free(guard, plan->of[i].answers);
        }
        tit_guard_free(guard, plan->slots);
        tit_guard_free(guard, plan);
    }
}

typedef struct reader {
    tit_lane_source source;
    tit_lane_state at; /* outside holds the largest sample, without sign */
    uint32_t widths[LANES];
    uint32_t heights[LANES];
} reader;

/* The samples around the next one of each lane. */
typedef struct near_lanes {
    __m256i left;
    __m256i before; /* the one to the left of that */
    __m256i up_left;
    __m256i up;
    __m256i guess; /* of the gradient, for the sample to the left */
} near_lanes;

/* Axes as lanes count them, behind those of the sample to the left. */
enum {
    UP = HERE_AXES,
    UPPER_SLOPE,
    UP_SLOPE,
    RIGHT_SLOPE,
};

typedef enum set_kind {
    ONE_WORD = 0,
    ONE_VECTOR,
    VECTORS,
    IN_PARTS,
} set_kind;

/* Where a row and those that it depends on lie, and what is known of it before it is read. */
typedef struct row_view {
    channel_view of;
    const tit_set_stretch *row; /* the stretch that it lies in */
    const tit_set_stretch *columns; /* or null */
    int16_t *here;
    const int16_t *up;
    const int16_t *up_up;
    size_t to_channel; /* from a sample to the same one of the next channel */
    uint32_t earlier;
    bool asks_left; /* for more than how far the sample to the left is from its upper one */
    bool is_top;
    set_kind kind;
    uint32_t vectors; /* of a set */
} row_view;

/* Differences of samples, one of each lane, as places in a list of levels. */
typedef struct lane_values {
    int32_t of[LANES] __attribute__((aligned(32)));
} lane_values;

TIT_LANE_INLINE void spread_values(lane_values *to, __m256i v) {
    tit_spread((uint32_t *)(void *)to->of, _mm256_add_epi32(v, _mm256_set1_epi32(REACH)));
}

TIT_LANE_INLINE __m256i median(__m256i left, __m256i up, __m256i gradient) {
    return _mm256_min_epi32(_mm256_max_epi32(gradient, _mm256_min_epi32(left, up)), _mm256_max_epi32(left, up));
}

/* What an earlier channel says at a column: its samples, and how far the gradient missed them. */
TIT_LANE_INLINE void look_before(const row_view *v, uint32_t x, uint32_t channel, lane_values *values,
                                 lane_values *misses) {
    const int16_t *here = v->here + (size_t)x * LANES - (channel + 1U) * v->to_channel;
    const int16_t *up = v->up + (size_t)x * LANES - (channel + 1U) * v->to_channel;
    const __m256i sample = tit_load_lanes(here);
    const __m256i left = tit_load_lanes(here - LANES);
    __m256i guess = left;
    if (!v->is_top) {
        const __m256i over = tit_load_lanes(up);
        guess = median(left, over, _mm256_sub_epi32(_mm256_add_epi32(left, over), tit_load_lanes(up - LANES)));
    }
    spread_values(values, sample);
    spread_values(misses, _mm256_sub_epi32(sample, guess));
}

TIT_LANE_INLINE __m256i load_set(const uint64_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

/* The only leaf in a set of one vector. */
TIT_LANE_INLINE uint32_t find_in_vector(__m256i set) {
    const __m256i is_empty = _mm256_cmpeq_epi64(set, _mm256_setzero_si256());
    const uint32_t empty = (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(is_empty));
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(set), _mm256_extracti128_si256(set, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    return (uint32_t)__builtin_ctz(~empty) * 64U + (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
}

/* The only leaf that is in all of some sets of several vectors. */
TIT_LANE_INLINE uint32_t find_in_vectors(const uint64_t *const *of, uint32_t sets, uint32_t vectors) {
    uint32_t empty = 0;
    __m256i any = _mm256_setzero_si256();
#pragma GCC unroll 1
    for (uint32_t i = 0; i < vectors; ++i) {
        __m256i set = load_set(of[0] + (size_t)i * TIT_SET_VECTOR);
#pragma GCC unroll 10
        for (uint32_t k = 1; k < sets; ++k) {
            set = _mm256_and_si256(set, load_set(of[k] + (size_t)i * TIT_SET_VECTOR));
        }
        const __m256i is_empty = _mm256_cmpeq_epi64(set, _mm256_setzero_si256());
        empty |= (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(is_empty)) << (TIT_SET_VECTOR * i);
        any = _mm256_or_si256(any, set);
    }
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(any), _mm256_extracti128_si256(any, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    return (uint32_t)__builtin_ctz(~empty) * 64U + (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
}

/* What the row and the column allow, which is the same for all lanes. */
typedef struct common_set {
    uint64_t word;
    __m256i vector;
} common_set;

TIT_LANE_INLINE common_set find_common(const row_view *v) {
    common_set c = {0, _mm256_setzero_si256()};
    if (v->kind == ONE_WORD) {
        c.word = v->of.sets[v->row->place];
        c.word &= (v->columns != NULL) ? v->of.sets[v->columns->place] : UINT64_MAX;
    } else if (v->kind == ONE_VECTOR) {
        c.vector = load_set(v->of.sets + v->row->place);
        c.vector =
            (v->columns != NULL) ? _mm256_and_si256(c.vector, load_set(v->of.sets + v->columns->place)) : c.vector;
    }
    return c;
}

/* The differences that questions are about, by their axes without the weighted error. */
TIT_LANE_INLINE void find_values(const row_view *v, const near_lanes *n, uint32_t x, lane_values values[MOST_AXES]) {
    const __m256i right = v->is_top ? n->up : tit_load_lanes(v->up + (size_t)(x + 1U) * LANES);
    const __m256i up_up = v->is_top ? n->up : tit_load_lanes(v->up_up + (size_t)x * LANES);
    const __m256i slope = _mm256_sub_epi32(n->left, n->up_left);
    if (v->asks_left) {
        spread_values(&values[TIT_SET_LEFT], n->left);
        spread_values(&values[TIT_SET_OUTER_SLOPE], _mm256_sub_epi32(n->left, n->before));
        spread_values(&values[TIT_SET_LEFT_LESS_GUESS], _mm256_sub_epi32(n->left, n->guess));
    }
    spread_values(&values[TIT_SET_GRADIENT], _mm256_add_epi32(slope, n->up));
    spread_values(&values[TIT_SET_LEFT_SLOPE], slope);
    spread_values(&values[UP], n->up);
    spread_values(&values[UPPER_SLOPE], _mm256_sub_epi32(n->up, up_up));
    spread_values(&values[UP_SLOPE], _mm256_sub_epi32(n->up_left, n->up));
    spread_values(&values[RIGHT_SLOPE], _mm256_sub_epi32(n->up, right));
#pragma GCC unroll 3
    for (uint32_t k = 0; k < v->earlier; ++k) {
        look_before(v, x, k, &values[PLAIN_AXES + 2U * k], &values[PLAIN_AXES + 2U * k + 1U]);
    }
}

/* Where the set for a value of one lane lies, or how far on from the one of another value. */
TIT_LANE_INLINE size_t place_of(const row_view *v, const lane_values *values, uint32_t axis, uint32_t lane) {
    return v->of.levels[axis + ((axis >= HERE_AXES) ? 1U : 0U)][values[axis].of[lane]];
}

TIT_LANE_INLINE const uint64_t *set_of_pair(const row_view *v, const lane_values *values, uint32_t axis, uint32_t other,
                                            uint32_t lane) {
    return v->of.sets + place_of(v, values, axis, lane) + place_of(v, values, other, lane);
}

/* Finds the leaf of one lane in tables for pairs of values. */
TIT_LANE_INLINE uint32_t find_in_sets(const row_view *v, common_set common, const lane_values *values, uint32_t lane) {
    const uint64_t *of[TIT_SET_PAIRS + 2];
    uint32_t sets = 0;
    of[sets++] = set_of_pair(v, values, TIT_SET_GRADIENT, TIT_SET_LEFT_SLOPE, lane);
    of[sets++] = set_of_pair(v, values, UP, UPPER_SLOPE, lane);
    of[sets++] = set_of_pair(v, values, UP_SLOPE, RIGHT_SLOPE, lane);
    if (v->asks_left) {
        of[sets++] = set_of_pair(v, values, TIT_SET_LEFT, TIT_SET_OUTER_SLOPE, lane);
        of[sets++] = v->of.sets + place_of(v, values, TIT_SET_LEFT_LESS_GUESS, lane);
    }
#pragma GCC unroll 3
    for (uint32_t k = 0; k < v->earlier; ++k) {
        of[sets++] = set_of_pair(v, values, PLAIN_AXES + 2U * k, PLAIN_AXES + 2U * k + 1U, lane);
    }
    if (v->kind == VECTORS) {
        of[sets++] = v->of.sets + v->row->place;
        of[sets++] = v->of.sets + ((v->columns != NULL) ? v->columns->place : v->row->place);
        return find_in_vectors(of, sets, v->vectors);
    }
#pragma GCC unroll 8
    for (uint32_t k = 0; k < sets; ++k) {
        if (v->kind == ONE_VECTOR) {
            common.vector = _mm256_and_si256(common.vector, load_set(of[k]));
        } else {
            common.word &= of[k][0];
        }
    }
    return (v->kind == ONE_VECTOR) ? find_in_vector(common.vector) : (uint32_t)__builtin_ctzll(common.word);
}

/* The same in the tables of a tree in parts. fixed holds the places of the sets for the row and the column. */
TIT_LANE_INLINE uint32_t search_parts(const tit_leaf_parts *p, const lane_values *values, const uint32_t *fixed,
                                      uint32_t lane, uint32_t axes) {
    size_t places[MOST_AXES];
    uint64_t allowed = p->sets_of[fixed[0]] & p->sets_of[fixed[1]];
#pragma GCC unroll 16
    for (uint32_t i = 0; i < axes; ++i) {
        places[i] = p->levels[i + ((i >= HERE_AXES) ? 1U : 0U)][values[i].of[lane]];
        allowed &= p->sets_of[places[i]];
    }
    for (;;) { /* more than once only when a part has leaves for all levels, but none for them together */
        const uint32_t part = (uint32_t)__builtin_ctzll(allowed);
        const uint64_t *table = p->sets_of + p->starts[part];
        uint64_t set = table[fixed[0]] & table[fixed[1]];
#pragma GCC unroll 16
        for (uint32_t i = 0; i < axes; ++i) {
            set &= table[places[i]];
        }
        if (set != 0U) {
            return p->first_answers[part] + (uint32_t)__builtin_ctzll(set);
        }
        allowed &= allowed - 1U;
    }
}

/* Called for each lane, as it is too long to stand in loops eight times. */
TIT_AVX2 __attribute__((noinline)) static uint32_t find_in_parts(const tit_leaf_parts *p, const lane_values *values,
                                                                 const uint32_t *fixed, uint32_t lane) {
    switch (p->earlier) {
    case 0:
        return search_parts(p, values, fixed, lane, PLAIN_AXES);
    case 1:
        return search_parts(p, values, fixed, lane, PLAIN_AXES + 2U);
    case 2:
        return search_parts(p, values, fixed, lane, PLAIN_AXES + 4U);
    default:
        return search_parts(p, values, fixed, lane, MOST_AXES);
    }
}

/* What the leaves add to their numbers. */
TIT_LANE_INLINE __m256i guess_by(__m256i answers, const near_lanes *n) {
    const __m256i left = n->left;
    const __m256i up = n->up;
    const __m256i slope = _mm256_sub_epi32(left, n->up_left);
    const __m256i sum = _mm256_add_epi32(left, up);
    const __m256i mean = _mm256_srai_epi32(_mm256_add_epi32(sum, _mm256_srli_epi32(sum, 31)), 1);
    const __m256i is_left =
        _mm256_cmpgt_epi32(_mm256_abs_epi32(slope), _mm256_abs_epi32(_mm256_sub_epi32(up, n->up_left)));
    const __m256i guesses[TIT_PREDICT_GRADIENT] = {left, up, mean, _mm256_blendv_epi8(up, left, is_left),
                                                   median(left, up, _mm256_add_epi32(slope, up))};
    const __m256i predictor = _mm256_and_si256(answers, _mm256_set1_epi32((1 << PREDICTOR_BITS) - 1));
    __m256i guess = _mm256_srai_epi32(answers, OFFSET_SHIFT);
#pragma GCC unroll 5
    for (int32_t i = 0; i < TIT_PREDICT_GRADIENT; ++i) {
        const __m256i is_this = _mm256_cmpeq_epi32(predictor, _mm256_set1_epi32(i + 1));
        guess = _mm256_add_epi32(guess, _mm256_and_si256(is_this, guesses[i]));
    }
    return guess;
}

/* Reads one sample of every lane. ended has all bits of the lanes that are behind the end of their row. */
TIT_LANE_INLINE void step(reader *r, const row_view *v, near_lanes *n, uint32_t x, __m256i ended) {
    lane_values values[MOST_AXES];
    const uint8_t *from[LANES];
    uint32_t inside[LANES] __attribute__((aligned(32)));
    int32_t told_of[LANES];
    if (v->is_top) {
        n->up = n->up_left = n->left;
    }
    find_values(v, n, x, values);
    const common_set common = find_common(v);
    const uint32_t fixed[2] = {v->row->place, (v->columns != NULL) ? v->columns->place : v->row->place};
    tit_spread(inside, tit_slot_numbers(&r->source, r->at.states));
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        const uint32_t leaf =
            (v->kind == IN_PARTS) ? find_in_parts(v->of.parts, values, fixed, i) : find_in_sets(v, common, values, i);
        from[i] = (const uint8_t *)(r->source.slots + (v->of.answers[leaf].first + inside[i]));
        told_of[i] = v->of.answers[leaf].told;
    }
    const __m256i told =
        _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_setr_epi32(told_of[0], told_of[1], told_of[2], told_of[3])),
                                _mm_setr_epi32(told_of[4], told_of[5], told_of[6], told_of[7]), 1);
    __m256i slot[4];
    tit_load_slots(from, slot);
    const tit_lane_state start = r->at;
    __m256i raw;
    __m256i rest;
    const __m256i token = tit_take_parts(&r->source, &r->at, slot, TIT_LANE_RAW_BITS, &raw, &rest);
    const __m256i low =
        _mm256_and_si256(_mm256_srli_epi32(told, PREDICTOR_BITS), _mm256_set1_epi32((1 << LOW_BITS) - 1));
    const __m256i number = _mm256_add_epi32(token, _mm256_sllv_epi32(rest, low));
    const __m256i sign = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_and_si256(number, _mm256_set1_epi32(1)));
    const __m256i change = _mm256_xor_si256(_mm256_srli_epi32(number, 1), sign);
    __m256i sample = _mm256_add_epi32(guess_by(told, n), change);
    sample = _mm256_andnot_si256(ended, sample);
    tit_keep_lanes(&r->at, &start, ended);
    r->at.outside = _mm256_max_epi32(r->at.outside, _mm256_abs_epi32(sample));
    /* Too large ones spoil their lane, but must not lead out of the tables. */
    sample = _mm256_max_epi32(_mm256_min_epi32(sample, _mm256_set1_epi32(SAMPLE)), _mm256_set1_epi32(-SAMPLE));
    tit_store_lanes(v->here + (size_t)x * LANES, sample);
    n->guess = _mm256_add_epi32(_mm256_sub_epi32(n->left, n->up_left), n->up);
    n->before = (x > 0U) ? n->left : sample;
    n->left = sample;
    n->up_left = n->up;
    if (!v->is_top) {
        n->up = tit_load_lanes(v->up + (size_t)(x + 1U) * LANES);
    }
}

TIT_LANE_INLINE void read_row(reader *r, row_view v, const uint32_t widths[LANES]) {
    reader local = *r; /* a copy that nothing else points to stays in registers */
    uint32_t widest = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        widest = (widths[i] > widest) ? widths[i] : widest;
    }
    near_lanes n;
    n.up = v.is_top ? _mm256_setzero_si256() : tit_load_lanes(v.up);
    n.left = n.before = n.up_left = n.up;
    n.guess = _mm256_setzero_si256();
    const __m256i ends = _mm256_loadu_si256((const __m256i *)(const void *)widths);
    for (uint32_t x = 0; x < widest; ++x) {
        if (v.columns != NULL) {
            v.columns += (x > v.columns->last) ? 1U : 0U;
        }
        step(&local, &v, &n, x, _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)x + 1), ends));
    }
    *r = local;
}

typedef void (*row_reader)(reader *r, row_view v, const uint32_t widths[LANES]);

/* A loop of its own for what stays the same all the way. */
#define ROW_READER(name, the_kind, the_asks_left, the_earlier, the_is_top)                                             \
    TIT_AVX2 static void name(reader *r, row_view v, const uint32_t widths[LANES]) {                                   \
        v.kind = the_kind;                                                                                             \
        v.asks_left = the_asks_left;                                                                                   \
        v.earlier = the_earlier;                                                                                       \
        v.is_top = the_is_top;                                                                                         \
        read_row(r, v, widths);                                                                                        \
    }

/* By the number of earlier channels that are asked for. */
#define ROW_READERS(name, kind, asks_left)                                                                             \
    ROW_READER(name##_0, kind, asks_left, 0U, false)                                                                   \
    ROW_READER(name##_1, kind, asks_left, 1U, false)                                                                   \
    ROW_READER(name##_2, kind, asks_left, 2U, false)

ROW_READERS(word_by_slope, ONE_WORD, false)
ROW_READERS(word_by_left, ONE_WORD, true)
ROW_READERS(vector_by_slope, ONE_VECTOR, false)
ROW_READERS(vector_by_left, ONE_VECTOR, true)
ROW_READERS(vectors, VECTORS, true)
ROW_READER(read_any, v.kind, true, v.earlier, v.is_top)

static row_reader find_reader(const row_view *v) {
    static const row_reader readers[IN_PARTS][2][MOST_BEFORE + 1] = {
        [ONE_WORD] = {{word_by_slope_0, word_by_slope_1, word_by_slope_2},
                      {word_by_left_0, word_by_left_1, word_by_left_2}},
        [ONE_VECTOR] = {{vector_by_slope_0, vector_by_slope_1, vector_by_slope_2},
                        {vector_by_left_0, vector_by_left_1, vector_by_left_2}},
        [VECTORS] = {{vectors_0, vectors_1, vectors_2}, {vectors_0, vectors_1, vectors_2}},
    };
    const bool is_rare = v->is_top || v->kind == IN_PARTS || v->earlier > MOST_BEFORE;
    return is_rare ? read_any : readers[v->kind][v->asks_left ? 1U : 0U][v->earlier];
}

static row_view open_view(const set_channel *c) {
    if (c->parts != NULL) {
        const tit_leaf_parts *p = c->parts;
        return (row_view){.of = {p->levels, p->sets_of, c->answers, p},
                          .row = p->rows,
                          .columns = p->columns,
                          .earlier = p->earlier,
                          .asks_left = true,
                          .kind = IN_PARTS};
    }
    const tit_leaf_sets *s = c->sets;
    return (row_view){.of = {s->levels, s->sets, c->answers, NULL},
                      .row = s->rows,
                      .columns = s->columns,
                      .earlier = s->earlier,
                      .asks_left = tit_sets_ask_left(s),
                      .vectors = s->words / TIT_SET_VECTOR,
                      .kind = (s->words == 1U)               ? ONE_WORD
                              : (s->words == TIT_SET_VECTOR) ? ONE_VECTOR
                                                             : VECTORS};
}

static titellus_status read_channels(tit_guard *guard, const tit_set_plan *plan, reader *r, tit_lane_batch *b) {
    for (uint32_t c = 0; c < plan->channels; ++c) {
        row_view v = open_view(&plan->of[c]);
        if (!tit_guard_spend(guard, (uint64_t)b->width * b->height * LANES)) {
            return tit_guard_status(guard);
        }
        for (uint32_t y = 0; y < b->height; ++y) {
            int16_t *here = b->samples + c * b->channel + y * b->row;
            v.row += (y > v.row->last) ? 1U : 0U;
            v.here = here;
            v.up = here - ((y > 0U) ? b->row : 0U);
            v.up_up = here - ((y < 2U) ? y : 2U) * b->row;
            v.to_channel = b->channel;
            v.is_top = y == 0U;
            uint32_t widths[LANES];
            uint32_t widest = 0;
            for (uint32_t i = 0; i < LANES; ++i) {
                widths[i] = (y < r->heights[i]) ? r->widths[i] : 0U;
                widest = (widths[i] > widest) ? widths[i] : widest;
            }
            find_reader (&v)(r, v, widths);
            /* What stands to the upper right of the last column is what stands above it, and zero in lanes that ended. */
            memset(here + (size_t)widest * LANES, 0, LANES * sizeof *here);
            for (uint32_t i = 0; i < LANES; ++i) {
                if (widths[i] > 0U) {
                    here[(size_t)widths[i] * LANES + i] = here[(size_t)(widths[i] - 1U) * LANES + i];
                }
            }
            if (y % CANCEL_ROWS == 0U && !tit_guard_spend(guard, 0U)) {
                return tit_guard_status(guard);
            }
        }
    }
    return TITELLUS_OK;
}

/* Marks the lanes whose streams fit what they were read as. */
static void check_lanes(const reader *r, tit_lane_batch *b) {
    uint32_t places[LANES];
    uint32_t states[LANES];
    uint32_t largest[LANES];
    memcpy(places, &r->at.places, sizeof places);
    memcpy(states, &r->at.states, sizeof states);
    memcpy(largest, &r->at.outside, sizeof largest);
    for (uint32_t i = 0; i < b->count; ++i) {
        b->done[i] = b->done[i] && places[i] <= r->source.ends[i] && states[i] == TIT_ANS_INITIAL &&
                     largest[i] <= (uint32_t)SAMPLE;
    }
}

titellus_status tit_set_lanes_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                   tit_lane_batch *b) {
    tit_lane_stream streams[LANES] = {{0}};
    reader r;
    memset(&r, 0, sizeof r);
    bool is_any = false;
    b->lanes = LANES;
    for (uint32_t i = 0; i < b->count; ++i) {
        const uint32_t stream = tit_frame_group_stream(&frame->header, b->groups[i]);
        b->done[i] = stream >= plan->sets->first && stream <= plan->sets->last &&
                     tit_lane_open(c, frame, plan, b->groups[i], &b->colour_types[i], &streams[i]);
        if (b->done[i]) {
            const tit_area a = tit_area_of_group(&frame->header, b->groups[i]);
            r.widths[i] = a.width;
            r.heights[i] = a.height;
            b->width = (a.width > b->width) ? a.width : b->width;
            b->height = (a.height > b->height) ? a.height : b->height;
            is_any = true;
        }
    }
    titellus_status status = tit_guard_status(c->guard);
    if (!is_any || status != TITELLUS_OK) {
        return status;
    }
    if (tit_lane_streams_join(c->guard, streams, &r.source, &r.at) &&
        tit_lane_reserve(c->guard, b, plan->channels, 0U) != NULL) {
        r.source.slots = plan->sets->slots;
        r.source.log_alphabet = plan->sets->log_alphabet;
        status = read_channels(c->guard, plan->sets, &r, b);
        check_lanes(&r, b);
    } else {
        memset(b->done, 0, sizeof b->done);
        b->height = 0;
        status = tit_guard_status(c->guard);
    }
    tit_guard_free(c->guard, r.source.data);
    return status;
}

#endif
