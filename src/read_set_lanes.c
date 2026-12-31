#include "read_set_lanes.h"

#include "read_leaf_sets.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    SAMPLE = TIT_SET_SAMPLE,
    REACH = TIT_SET_REACH,
    MOST_WORDS = TIT_SET_MOST_WORDS,
    VECTOR_WORDS = 4,
    /* An answer: the predictor, then how many low bits of a number stand in its token, and above them the offset. */
    PREDICTOR_BITS = 4,
    LOW_BITS = 4,
    OFFSET_SHIFT = PREDICTOR_BITS + LOW_BITS,
    MOST_OFFSET = 1 << 15,
    SIMPLE = (1 << (TIT_PREDICT_GRADIENT + 1)) - 1, /* the first six predictors */
    MOST_BEFORE = 2, /* earlier channels that loops of their own are made for */
    CANCEL_ROWS = 64,
};

typedef struct set_channel {
    tit_leaf_sets *sets;
    int32_t answers[64 * MOST_WORDS]; /* of each leaf */
} set_channel;

struct tit_set_plan {
    uint32_t first; /* the streams that it is for, both within */
    uint32_t last;
    uint32_t channels;
    uint32_t log_alphabet;
    tit_lane_slot *slots;
    set_channel of[TIT_LANE_CHANNELS];
};

/* Whether lanes can add what the leaves say. */
static bool pack_answers(set_channel *c, const tit_codes *codes, const tit_read_tree *tree) {
    uint32_t leaves = 0;
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        leaves += (n->property == TIT_READ_LEAF) ? 1U : 0U;
        if (n->property == TIT_READ_LEAF && (n->value < -MOST_OFFSET || n->value > MOST_OFFSET)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < leaves; ++i) {
        const tit_leaf_answer *a = &c->sets->answers[i];
        const uint32_t low = codes->configs[a->code].lsb;
        c->answers[i] = a->offset * (1 << OFFSET_SHIFT) + (int32_t)(low << PREDICTOR_BITS | a->predictor);
    }
    return true;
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
    const titellus_status status = tit_leaf_sets_open(guard, pruned, earlier, coding->codes.log_alphabet, &c->sets);
    *fits = c->sets != NULL && c->sets->words <= (uint32_t)MOST_WORDS && pack_answers(c, &coding->codes, pruned);
    return status;
}

titellus_status tit_set_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_set_plan **plan) {
    const tit_coding *coding = frame->coding;
    const tit_codes *codes = &coding->codes;
    *plan = NULL;
    uint32_t first = tit_frame_group_stream(&frame->header, 0U);
    uint32_t last = first + tit_frame_groups(&frame->header) - 1U;
    narrow_streams(&coding->tree, &first, &last);
    if (codes->prefix || codes->copies || coding->tree.count < 2U || first == last) {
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

/* Where a row and those that it depends on lie, and what is known of it before it is read. */
typedef struct row_view {
    const set_channel *channel;
    const uint64_t *row_set;
    int16_t *here;
    const int16_t *up;
    const int16_t *up_up;
    size_t to_channel; /* from a sample to the same one of the next channel */
    uint32_t earlier;
    uint32_t asked; /* of the pairs that hang on the sample to the left */
    bool is_top;
    uint32_t vectors; /* of a set, or 0 for sets of one word */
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

/* The only leaf that is in all of some sets, each of so many vectors. */
TIT_LANE_INLINE uint32_t find_leaf(const uint64_t *const *of, uint32_t sets, uint32_t vectors) {
    uint32_t empty = 0;
    __m256i any = _mm256_setzero_si256();
#pragma GCC unroll 1
    for (uint32_t i = 0; i < vectors; ++i) {
        __m256i set = load_set(of[0] + (size_t)i * VECTOR_WORDS);
#pragma GCC unroll 10
        for (uint32_t k = 1; k < sets; ++k) {
            set = _mm256_and_si256(set, load_set(of[k] + (size_t)i * VECTOR_WORDS));
        }
        const __m256i is_empty = _mm256_cmpeq_epi64(set, _mm256_setzero_si256());
        empty |= (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(is_empty)) << (VECTOR_WORDS * i);
        any = _mm256_or_si256(any, set);
    }
    const __m128i half = _mm_or_si128(_mm256_castsi256_si128(any), _mm256_extracti128_si256(any, 1));
    const __m128i one = _mm_or_si128(half, _mm_unpackhi_epi64(half, half));
    return (uint32_t)__builtin_ctz(~empty) * 64U + (uint32_t)__builtin_ctzll((uint64_t)_mm_cvtsi128_si64(one));
}

/* Finds the leaf of each lane at a column. */
TIT_LANE_INLINE void find_leaves(const row_view *v, const near_lanes *n, uint32_t x, const uint64_t *column_set,
                                 uint32_t leaves[LANES]) {
    enum { SLOPES = 9 };
    const tit_leaf_sets *s = v->channel->sets;
    lane_values values[SLOPES + 2 * TIT_SET_BEFORE];
    const __m256i right = v->is_top ? n->up : tit_load_lanes(v->up + (size_t)(x + 1U) * LANES);
    const __m256i up_up = v->is_top ? n->up : tit_load_lanes(v->up_up + (size_t)x * LANES);
    const __m256i slope = _mm256_sub_epi32(n->left, n->up_left);
    const bool asks_left = (v->asked >> TIT_PAIR_LEFT & 1U) != 0U;
    const bool asks_miss = (v->asked >> TIT_PAIR_MISS & 1U) != 0U;
    if (asks_left) {
        spread_values(&values[TIT_SET_LEFT], n->left);
        spread_values(&values[TIT_SET_OUTER_SLOPE], _mm256_sub_epi32(n->left, n->before));
    }
    spread_values(&values[TIT_SET_GRADIENT], _mm256_add_epi32(slope, n->up));
    spread_values(&values[TIT_SET_LEFT_SLOPE], slope);
    if (asks_miss) {
        spread_values(&values[TIT_SET_LEFT_LESS_GUESS], _mm256_sub_epi32(n->left, n->guess));
    }
    lane_values *above = &values[5];
    spread_values(&above[0], n->up);
    spread_values(&above[1], _mm256_sub_epi32(n->up, up_up));
    spread_values(&above[2], _mm256_sub_epi32(n->up_left, n->up));
    spread_values(&above[3], _mm256_sub_epi32(n->up, right));
    for (uint32_t k = 0; k < v->earlier; ++k) {
        look_before(v, x, k, &values[SLOPES + 2U * k], &values[SLOPES + 2U * k + 1U]);
    }
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        const uint64_t *of[2 + TIT_SET_PAIRS] = {v->row_set, column_set};
        uint32_t pairs = 2;
        of[pairs++] = s->sets + s->levels[TIT_SET_GRADIENT][values[TIT_SET_GRADIENT].of[i]] +
                      s->levels[TIT_SET_LEFT_SLOPE][values[TIT_SET_LEFT_SLOPE].of[i]];
        of[pairs++] = s->sets + s->levels[TIT_SET_UP][above[0].of[i]] + s->levels[TIT_SET_UPPER_SLOPE][above[1].of[i]];
        of[pairs++] =
            s->sets + s->levels[TIT_SET_UP_SLOPE][above[2].of[i]] + s->levels[TIT_SET_RIGHT_SLOPE][above[3].of[i]];
        if (asks_left) {
            of[pairs++] = s->sets + s->levels[TIT_SET_LEFT][values[TIT_SET_LEFT].of[i]] +
                          s->levels[TIT_SET_OUTER_SLOPE][values[TIT_SET_OUTER_SLOPE].of[i]];
        }
        if (asks_miss) {
            of[pairs++] = s->sets + s->levels[TIT_SET_LEFT_LESS_GUESS][values[TIT_SET_LEFT_LESS_GUESS].of[i]];
        }
#pragma GCC unroll 3
        for (uint32_t k = 0; k < v->earlier; ++k) {
            of[pairs++] = s->sets + s->levels[TIT_SET_BEFORE_VALUES + 2U * k][values[SLOPES + 2U * k].of[i]] +
                          s->levels[TIT_SET_BEFORE_VALUES + 2U * k + 1U][values[SLOPES + 2U * k + 1U].of[i]];
        }
        if (v->vectors > 0U) {
            leaves[i] = find_leaf(of, pairs, v->vectors);
        } else {
            uint64_t set = of[0][0];
#pragma GCC unroll 10
            for (uint32_t k = 1; k < pairs; ++k) {
                set &= of[k][0];
            }
            leaves[i] = (uint32_t)__builtin_ctzll(set);
        }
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
TIT_LANE_INLINE void step(reader *r, const row_view *v, near_lanes *n, uint32_t x, const uint64_t *column_set,
                          __m256i ended) {
    uint32_t leaves[LANES] __attribute__((aligned(32)));
    const uint8_t *from[LANES];
    uint32_t inside[LANES] __attribute__((aligned(32)));
    int32_t answers[LANES];
    if (v->is_top) {
        n->up = n->up_left = n->left;
    }
    find_leaves(v, n, x, column_set, leaves);
    tit_spread(inside, tit_slot_numbers(&r->source, r->at.states));
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        from[i] = (const uint8_t *)(r->source.slots + (v->channel->sets->answers[leaves[i]].first + inside[i]));
        answers[i] = v->channel->answers[leaves[i]];
    }
    const __m256i told =
        _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_setr_epi32(answers[0], answers[1], answers[2], answers[3])),
                                _mm_setr_epi32(answers[4], answers[5], answers[6], answers[7]), 1);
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

#define ALL_4 UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX

TIT_LANE_INLINE void read_row(reader *r, row_view v, const uint32_t widths[LANES], uint32_t asked, uint32_t earlier,
                              bool is_top, uint32_t vectors) {
    static const uint64_t all[MOST_WORDS] = {ALL_4, ALL_4, ALL_4, ALL_4};
    const tit_leaf_sets *s = v.channel->sets;
    const tit_set_stretch *column = s->columns;
    reader local = *r; /* a copy that nothing else points to stays in registers */
    v.asked = asked;
    v.earlier = earlier;
    v.is_top = is_top;
    v.vectors = vectors;
    uint32_t widest = 0;
    for (uint32_t i = 0; i < LANES; ++i) {
        widest = (widths[i] > widest) ? widths[i] : widest;
    }
    near_lanes n;
    n.up = is_top ? _mm256_setzero_si256() : tit_load_lanes(v.up);
    n.left = n.before = n.up_left = n.up;
    n.guess = _mm256_setzero_si256();
    const __m256i ends = _mm256_loadu_si256((const __m256i *)(const void *)widths);
    for (uint32_t x = 0; x < widest; ++x) {
        const uint64_t *column_set = all;
        if (column != NULL) {
            column += (x > column->last) ? 1U : 0U;
            column_set = s->sets + column->place;
        }
        step(&local, &v, &n, x, column_set, _mm256_cmpgt_epi32(_mm256_set1_epi32((int32_t)x + 1), ends));
    }
    *r = local;
}

typedef void (*row_reader)(reader *r, row_view v, const uint32_t widths[LANES]);

#define ROW_READER(name, asked, earlier, is_top, vectors)                                                              \
    TIT_AVX2 static void name(reader *r, row_view v, const uint32_t widths[LANES]) {                                   \
        read_row(r, v, widths, asked, earlier, is_top, vectors);                                                       \
    }

/* For sets of one word and of one vector, by the number of earlier channels that are asked for. */
#define ROW_READERS(name, asked)                                                                                       \
    ROW_READER(name##_narrow_0, asked, 0U, false, 0U)                                                                  \
    ROW_READER(name##_narrow_1, asked, 1U, false, 0U)                                                                  \
    ROW_READER(name##_narrow_2, asked, 2U, false, 0U)                                                                  \
    ROW_READER(name##_wide_0, asked, 0U, false, 1U)                                                                    \
    ROW_READER(name##_wide_1, asked, 1U, false, 1U)                                                                    \
    ROW_READER(name##_wide_2, asked, 2U, false, 1U)                                                                    \
    static const row_reader name[2][MOST_BEFORE + 1] = {{name##_narrow_0, name##_narrow_1, name##_narrow_2},           \
                                                        {name##_wide_0, name##_wide_1, name##_wide_2}};

enum {
    ASKS_SLOPE = 1 << TIT_PAIR_GRADIENT,
    ASKS_ALL = ASKS_SLOPE | 1 << TIT_PAIR_LEFT | 1 << TIT_PAIR_MISS,
};

ROW_READERS(by_slope, ASKS_SLOPE)
ROW_READERS(by_all, ASKS_ALL)
ROW_READER(read_any, ASKS_ALL, v.earlier, false, v.vectors)
ROW_READER(read_top, ASKS_ALL, v.earlier, true, v.vectors)

static row_reader find_reader(const tit_leaf_sets *s, bool is_top) {
    if (is_top) {
        return read_top;
    }
    if (s->words > VECTOR_WORDS || s->earlier > MOST_BEFORE) {
        return read_any;
    }
    const uint32_t is_wide = (s->words > 1U) ? 1U : 0U;
    return ((s->asked & (ASKS_ALL & ~ASKS_SLOPE)) == 0U) ? by_slope[is_wide][s->earlier] : by_all[is_wide][s->earlier];
}

static titellus_status read_channels(tit_guard *guard, const tit_set_plan *plan, reader *r, tit_lane_batch *b) {
    for (uint32_t c = 0; c < plan->channels; ++c) {
        const tit_leaf_sets *s = plan->of[c].sets;
        const tit_set_stretch *stretch = s->rows;
        if (!tit_guard_spend(guard, (uint64_t)b->width * b->height * LANES)) {
            return tit_guard_status(guard);
        }
        for (uint32_t y = 0; y < b->height; ++y) {
            int16_t *here = b->samples + c * b->channel + y * b->row;
            stretch += (y > stretch->last) ? 1U : 0U;
            const row_view v = {
                .channel = &plan->of[c],
                .row_set = s->sets + stretch->place,
                .here = here,
                .up = here - ((y > 0U) ? b->row : 0U),
                .up_up = here - ((y < 2U) ? y : 2U) * b->row,
                .to_channel = b->channel,
                .earlier = s->earlier,
                .vectors = s->words / VECTOR_WORDS,
            };
            uint32_t widths[LANES];
            for (uint32_t i = 0; i < LANES; ++i) {
                widths[i] = (y < r->heights[i]) ? r->widths[i] : 0U;
            }
            find_reader(s, y == 0U)(r, v, widths);
            /* What stands to the upper right of the last column is what stands above it. */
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
