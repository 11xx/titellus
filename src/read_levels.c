#include "read_levels.h"

#if TIT_VECTORS

enum {
    LANES = TIT_MOST_LANES,
    HALVES = LANES / TIT_LANES,
    ANSWER_BITS = 11, /* of a stream that one look into a table covers */
    ANSWERS = 1 << ANSWER_BITS,
    LENGTH_BITS = 4, /* of an answer; the number stands above them */
    STEPS = 57 / ANSWER_BITS, /* numbers of a lane that a word holds */
    MOST_SIZE = 15, /* of slopes: steeper ones are not told apart */
    MOST_CELLS = 16,
    LARGEST_NUMBER = 1021,
    COPY = 512, /* in an answer: the start of a copy, to which its length less one is added */
    GIVEN = 56, /* bits that are put in front of a decoder to see what it makes of them */
    LARGEST = 510, /* samples up to this size keep the gradient within 16 bits */
};

typedef struct level_channel {
    uint8_t inner[MOST_SIZE + 1]; /* what a size counts for in the number of a cell */
    uint8_t outer[MOST_SIZE + 1];
    uint8_t places[MOST_CELLS]; /* of each cell: which one of the tables of this channel */
    uint8_t codes[MOST_CELLS]; /* of each table */
    uint32_t tables;
    uint16_t *answers; /* or null for a channel without samples; 0 where a table does not know */
} level_channel;

struct tit_level_plan {
    const tit_codes *codes;
    uint32_t channels;
    level_channel of[TIT_LANE_CHANNELS];
};

/* Notes a size at which answers of a tree change, with a bit for each. */
static bool note_limit(uint32_t *limits, int32_t value) {
    const int32_t size = (value >= 0) ? value : -1 - value;
    if (size >= MOST_SIZE) {
        return false;
    }
    *limits |= 1U << (uint32_t)size;
    return true;
}

static bool find_limits(const tit_read_tree *tree, uint32_t *inner, uint32_t *outer) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            if (n->predictor != (uint8_t)TIT_PREDICT_GRADIENT || n->value != 0 || n->multiplier != 1U) {
                return false;
            }
            continue;
        }
        const bool is_inner = n->property == TIT_LEFT_SLOPE || n->property == TIT_UP_SLOPE;
        const bool is_outer = n->property == TIT_RIGHT_SLOPE || n->property == TIT_OUTER_SLOPE;
        if ((!is_inner && !is_outer) || !note_limit(is_inner ? inner : outer, n->value)) {
            return false;
        }
    }
    return true;
}

/* A slope for each level with its sign, from the steepest one down to the steepest one up. */
static uint32_t list_slopes(uint32_t limits, int32_t slopes[2 * MOST_SIZE + 1]) {
    uint32_t count = 0;
    for (int32_t size = MOST_SIZE - 1; size >= 0; --size) {
        if ((limits >> (uint32_t)size & 1U) != 0U) {
            slopes[count++] = -size - 1;
        }
    }
    slopes[count++] = 0;
    for (int32_t size = 0; size < MOST_SIZE; ++size) {
        if ((limits >> (uint32_t)size & 1U) != 0U) {
            slopes[count++] = size + 1;
        }
    }
    return count;
}

/* The larger size of two slopes on such a list. */
static uint32_t steeper(uint32_t a, uint32_t b, uint32_t count) {
    const uint32_t middle = count / 2U;
    const uint32_t x = (a > middle) ? a - middle : middle - a;
    const uint32_t y = (b > middle) ? b - middle : middle - b;
    return (x > y) ? x : y;
}

static bool give_code(level_channel *c, uint32_t cell, uint32_t code, bool is_new) {
    if (!is_new) {
        return c->codes[c->places[cell]] == code;
    }
    uint32_t place = 0;
    while (place < c->tables && c->codes[place] != code) {
        place += 1U;
    }
    if (place == c->tables) {
        c->codes[c->tables++] = (uint8_t)code;
    }
    c->places[cell] = (uint8_t)place;
    return true;
}

/* Finds the code of each cell. False when a tree tells more apart than a cell does. */
static bool fill_cells(level_channel *c, const tit_read_tree *tree) {
    uint32_t limits[2] = {0};
    if (!find_limits(tree, &limits[0], &limits[1])) {
        return false;
    }
    int32_t inner[2 * MOST_SIZE + 1];
    int32_t outer[2 * MOST_SIZE + 1];
    const uint32_t inner_count = list_slopes(limits[0], inner);
    const uint32_t outer_count = list_slopes(limits[1], outer);
    const uint32_t outer_levels = outer_count / 2U + 1U;
    if ((inner_count / 2U + 1U) * outer_levels > MOST_CELLS) {
        return false;
    }
    for (uint32_t size = 0; size <= MOST_SIZE; ++size) {
        const uint32_t below = (1U << size) - 1U;
        c->inner[size] = (uint8_t)((uint32_t)__builtin_popcount(limits[0] & below) * outer_levels);
        c->outer[size] = (uint8_t)__builtin_popcount(limits[1] & below);
    }
    uint32_t seen = 0;
    int32_t properties[TIT_OUTER_SLOPE + 1] = {0};
    for (uint32_t i = 0; i < inner_count * inner_count; ++i) {
        properties[TIT_LEFT_SLOPE] = inner[i / inner_count];
        properties[TIT_UP_SLOPE] = inner[i % inner_count];
        const uint32_t first = steeper(i / inner_count, i % inner_count, inner_count) * outer_levels;
        for (uint32_t k = 0; k < outer_count * outer_count; ++k) {
            properties[TIT_RIGHT_SLOPE] = outer[k / outer_count];
            properties[TIT_OUTER_SLOPE] = outer[k % outer_count];
            const uint32_t cell = first + steeper(k / outer_count, k % outer_count, outer_count);
            const bool is_new = (seen >> cell & 1U) == 0U;
            if (!give_code(c, cell, tit_tree_walk(tree->nodes, properties)->next, is_new)) {
                return false;
            }
            seen |= 1U << cell;
        }
    }
    return true;
}

/* A number or copy with the length of all its bits, from what a stream goes on with, or 0 when it does not fit. */
static uint16_t find_answer(const tit_codes *codes, uint32_t code, uint32_t bits) {
    tit_in in = {.bits = bits, .count = GIVEN};
    const uint32_t token = tit_prefix_token(codes, code, &in);
    const bool is_copy = codes->copies && token >= codes->first_length;
    const tit_uint_config config = is_copy ? codes->length_config : codes->configs[code];
    const uint32_t v = tit_token_value(config, is_copy ? token - codes->first_length : token, &in);
    const uint32_t used = GIVEN - in.count;
    const int32_t number = is_copy ? COPY + (int32_t)(v % COPY + codes->min_length) - 1 : tit_unpack_signed(v);
    const bool fits = is_copy ? v < COPY && number < 2 * COPY : number > -COPY && number < COPY;
    return (used <= ANSWER_BITS && fits && !tit_in_failed(&in)) ? (uint16_t)((uint32_t)number << LENGTH_BITS | used)
                                                                : 0U;
}

/* The answers for each way in which a stream may go on. Those that need fewer bits come again and again. */
static void fill_answers(const tit_codes *codes, uint32_t code, uint16_t *answers) {
    memset(answers, 0, ANSWERS * sizeof *answers);
    for (uint32_t i = 0; i < ANSWERS; ++i) {
        if (answers[i] != 0U) {
            continue;
        }
        const uint16_t answer = find_answer(codes, code, i);
        const uint32_t step = 1U << (answer & ((1U << LENGTH_BITS) - 1U));
        for (uint32_t k = i; answer != 0U && k < ANSWERS; k += step) {
            answers[k] = answer;
        }
    }
}

/* Whether all copies repeat the last number, whatever the width of a group is. */
static bool repeats_last(const tit_codes *codes) {
    if (!codes->copies) {
        return true;
    }
    const int32_t token = codes->lone[codes->distance_code];
    if (token < 0) {
        return false;
    }
    tit_in in = {.count = GIVEN};
    const uint32_t value = tit_token_value(codes->configs[codes->distance_code], (uint32_t)token, &in);
    return in.count == GIVEN && tit_copy_distance(value, 1U) == 1U && tit_copy_distance(value, 1024U) == 1U;
}

titellus_status tit_level_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_level_plan **plan) {
    const tit_coding *coding = frame->coding;
    const uint32_t known =
        1U << TIT_CHANNEL | 1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE | 1U << TIT_OUTER_SLOPE;
    *plan = NULL;
    if (!coding->codes.prefix || (coding->tree.asked & ~known) != 0U || coding->tree.earlier != 0U ||
        coding->tree.predictors != 1U << TIT_PREDICT_GRADIENT || !repeats_last(&coding->codes)) {
        return TITELLUS_OK;
    }
    tit_level_plan *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    tit_read_tree pruned = {.nodes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *pruned.nodes)};
    bool fits = p != NULL && pruned.nodes != NULL;
    if (fits) {
        p->codes = &coding->codes;
        p->channels = tit_plane_count(&c->kinds);
    }
    for (uint32_t i = 0; fits && i < p->channels; ++i) {
        level_channel *channel = &p->of[i];
        tit_tree_prune(&coding->tree, i, 0U, &pruned);
        fits = tit_guard_spend(c->guard, pruned.count) && fill_cells(channel, &pruned) &&
               tit_guard_spend(c->guard, (uint64_t)channel->tables * ANSWERS);
        if (fits) {
            channel->answers = tit_guard_alloc(c->guard, (size_t)channel->tables * ANSWERS, sizeof *channel->answers);
            fits = channel->answers != NULL;
        }
        for (uint32_t k = 0; fits && k < channel->tables; ++k) {
            fill_answers(p->codes, channel->codes[k], channel->answers + (size_t)k * ANSWERS);
        }
    }
    tit_guard_free(c->guard, pruned.nodes);
    if (!fits) {
        tit_level_plan_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    *plan = p;
    return TITELLUS_OK;
}

void tit_level_plan_close(tit_guard *guard, tit_level_plan *plan) {
    if (plan != NULL) {
        for (uint32_t i = 0; i < TIT_LANE_CHANNELS; ++i) {
            tit_guard_free(guard, plan->of[i].answers);
        }
        tit_guard_free(guard, plan);
    }
}

typedef struct reader {
    __m256i words[4]; /* the next bits of lanes 0, 1, 8 and 9, of 2, 3, 10 and 11, and so on */
    __m256i places[HALVES]; /* of these bits, when they were loaded */
    __m256i used; /* since then */
    __m256i copied; /* numbers of a copy that are still to come */
    __m256i last; /* number, which copies repeat */
    __m256i largest; /* size of a sample */
    __m256i vacant; /* all bits of lanes without a group, which copy zeros all the time */
    const tit_lane_source *sources; /* of the lower and the higher lanes */
    const tit_codes *codes;
} reader;

/* The samples around the next one. */
typedef struct near_lanes {
    __m256i left;
    __m256i left_left;
    __m256i up;
    __m256i corner;
} near_lanes;

/* What is known about a row, or about its first columns, before it is read. */
typedef struct row_kind {
    uint32_t lanes; /* that lie side by side in memory: LANES or half of them */
    bool is_top; /* nothing stands above */
    bool may_end; /* some lanes may be behind the end of their row */
} row_kind;

TIT_LANE_INLINE __m256i load_lanes(const int16_t *from, uint32_t lanes) {
    if (lanes == LANES) {
        return _mm256_loadu_si256((const __m256i *)(const void *)from);
    }
    return _mm256_zextsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)from));
}

TIT_LANE_INLINE void store_lanes(int16_t *to, __m256i v, uint32_t lanes) {
    if (lanes == LANES) {
        _mm256_storeu_si256((__m256i *)(void *)to, v);
    } else {
        _mm_storeu_si128((__m128i *)(void *)to, _mm256_castsi256_si128(v));
    }
}

/* Numbers of 16 bits as numbers of 64, in the order of words. */
TIT_LANE_INLINE void widen(__m256i v, __m256i wide[4]) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i low = _mm256_unpacklo_epi16(v, zero);
    const __m256i high = _mm256_unpackhi_epi16(v, zero);
    wide[0] = _mm256_unpacklo_epi32(low, zero);
    wide[1] = _mm256_unpackhi_epi32(low, zero);
    wide[2] = _mm256_unpacklo_epi32(high, zero);
    wide[3] = _mm256_unpackhi_epi32(high, zero);
}

TIT_LANE_INLINE __m128i load_pair(const tit_lane_source *s, const uint32_t at[2]) {
    const __m128d first = _mm_load_sd((const double *)(const void *)(s->data + at[0]));
    return _mm_castpd_si128(_mm_loadh_pd(first, (const double *)(const void *)(s->data + at[1])));
}

/* Loads the bits that come next. */
TIT_LANE_INLINE void refill(reader *r, uint32_t lanes) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i seven = _mm256_set1_epi32(7);
    uint32_t at[HALVES][TIT_LANES] __attribute__((aligned(32))) = {{0}};
    r->places[0] = _mm256_add_epi32(r->places[0], _mm256_cvtepu16_epi32(_mm256_castsi256_si128(r->used)));
    tit_spread(at[0], _mm256_min_epu32(_mm256_srli_epi32(r->places[0], 3), r->sources[0].stops));
    if (lanes == LANES) {
        r->places[1] = _mm256_add_epi32(r->places[1], _mm256_cvtepu16_epi32(_mm256_extracti128_si256(r->used, 1)));
        tit_spread(at[1], _mm256_min_epu32(_mm256_srli_epi32(r->places[1], 3), r->sources[1].stops));
    }
    r->used = zero;
    const __m256i shifts0 = _mm256_and_si256(r->places[0], seven);
    const __m256i shifts1 = _mm256_and_si256(r->places[1], seven);
    const __m256i low = _mm256_permute2x128_si256(shifts0, shifts1, 0x20);
    const __m256i high = _mm256_permute2x128_si256(shifts0, shifts1, 0x31);
    const __m256i shifts[4] = {_mm256_unpacklo_epi32(low, zero), _mm256_unpackhi_epi32(low, zero),
                               _mm256_unpacklo_epi32(high, zero), _mm256_unpackhi_epi32(high, zero)};
    for (uint32_t i = 0; i < 4U; ++i) {
        __m256i words = _mm256_zextsi128_si256(load_pair(&r->sources[0], at[0] + (size_t)i * 2U));
        if (lanes == LANES) {
            words = _mm256_inserti128_si256(words, load_pair(&r->sources[1], at[1] + (size_t)i * 2U), 1);
        }
        r->words[i] = _mm256_srlv_epi64(words, shifts[i]);
    }
}

/* What a reader keeps for its lanes, one by one. */
typedef struct lane_lists {
    uint32_t places[LANES];
    uint16_t used[LANES];
    int16_t numbers[LANES];
    uint16_t copied[LANES];
    uint16_t largest[LANES];
} lane_lists;

/* Reads the next number of a lane without tables. A copy begins with the number before it. */
static void read_slowly(const reader *r, uint32_t code, uint32_t lane, int16_t last, lane_lists *l) {
    const tit_lane_source *s = &r->sources[lane / TIT_LANES];
    const uint32_t end = s->ends[lane % TIT_LANES] / 8U;
    const uint32_t place = l->places[lane] + l->used[lane];
    if (place / 8U >= end) {
        l->places[lane] = UINT32_MAX / 2U; /* the stream has ended too early */
        l->largest[lane] = INT16_MAX;
        return;
    }
    tit_in in = tit_in_open(s->data + place / 8U, end - place / 8U);
    tit_in_fill(&in);
    tit_in_drop(&in, place % 8U);
    const uint32_t token = tit_prefix_token(r->codes, code, &in);
    tit_in_fill(&in);
    bool fits;
    if (r->codes->copies && token >= r->codes->first_length) {
        const uint32_t length = tit_token_value(r->codes->length_config, token - r->codes->first_length, &in);
        fits = length <= UINT16_MAX - r->codes->min_length;
        l->copied[lane] = fits ? (uint16_t)(length + r->codes->min_length - 1U) : 0U;
        l->numbers[lane] = last;
    } else {
        const int32_t number = tit_unpack_signed(tit_token_value(r->codes->configs[code], token, &in));
        fits = number >= -LARGEST_NUMBER && number <= LARGEST_NUMBER;
        l->numbers[lane] = fits ? (int16_t)number : 0;
    }
    if (!fits) {
        l->largest[lane] = INT16_MAX;
    }
    const uint32_t now = (uint32_t)(in.at - s->data) * 8U - (in.count - in.zeros);
    l->places[lane] = now - l->used[lane];
}

/* Fills in numbers that no table knows. No bits must be counted as used for them. Words have to be loaded again. */
TIT_AVX2 static __attribute__((noinline)) __m256i read_rare(reader *r, const level_channel *c, __m256i cells,
                                                            uint32_t missing, __m256i numbers) {
    lane_lists l;
    uint8_t cell[LANES][2];
    int16_t last[LANES];
    _mm256_storeu_si256((__m256i *)(void *)cell, cells);
    _mm256_storeu_si256((__m256i *)(void *)last, r->last);
    memcpy(l.places, r->places, sizeof l.places);
    memcpy(l.used, &r->used, sizeof l.used);
    memcpy(l.numbers, &numbers, sizeof l.numbers);
    memcpy(l.copied, &r->copied, sizeof l.copied);
    memcpy(l.largest, &r->largest, sizeof l.largest);
    for (; missing != 0U; missing &= missing - 1U) {
        const uint32_t lane = (uint32_t)__builtin_ctz(missing);
        read_slowly(r, c->codes[c->places[cell[lane][0]]], lane, last[lane], &l);
    }
    memcpy(r->places, l.places, sizeof l.places);
    memcpy(&r->copied, l.copied, sizeof l.copied);
    memcpy(&r->largest, l.largest, sizeof l.largest);
    return _mm256_loadu_si256((const __m256i *)(const void *)l.numbers);
}

TIT_LANE_INLINE __m128i load_answers(const uint16_t *answers, const uint64_t at[HALVES * 4][2], uint32_t half) {
    const uint64_t *a = at[half];
    const uint64_t *b = at[half + HALVES];
    const uint64_t *c = at[half + 2U * HALVES];
    const uint64_t *d = at[half + 3U * HALVES];
    __m128i first = _mm_cvtsi32_si128(answers[a[0]]);
    __m128i second = _mm_cvtsi32_si128(answers[c[0]]);
    first = _mm_insert_epi16(first, answers[a[1]], 1);
    second = _mm_insert_epi16(second, answers[c[1]], 1);
    first = _mm_insert_epi16(first, answers[b[0]], 2);
    second = _mm_insert_epi16(second, answers[d[0]], 2);
    first = _mm_insert_epi16(first, answers[b[1]], 3);
    second = _mm_insert_epi16(second, answers[d[1]], 3);
    return _mm_unpacklo_epi64(first, second);
}

/* The answers of the tables whose first ones are given, one for each lane. */
TIT_LANE_INLINE __m256i look_up(const reader *r, const uint16_t *answers, __m256i tables, uint32_t lanes) {
    uint64_t at[HALVES * 4][2] __attribute__((aligned(32)));
    __m256i wide[4];
    widen(tables, wide);
    for (uint32_t i = 0; i < 4U; ++i) {
        const __m256i bits = _mm256_and_si256(r->words[i], _mm256_set1_epi64x(ANSWERS - 1));
        _mm256_store_si256((__m256i *)(void *)at[2U * i], _mm256_or_si256(bits, wide[i]));
    }
    __asm__("" : "+m"(at));
    const __m128i low = load_answers(answers, (const uint64_t (*)[2])at, 0U);
    if (lanes != LANES) {
        return _mm256_zextsi128_si256(low);
    }
    return _mm256_inserti128_si256(_mm256_castsi128_si256(low), load_answers(answers, (const uint64_t (*)[2])at, 1U),
                                   1);
}

TIT_LANE_INLINE __m256i steepest(__m256i a, __m256i b) {
    return _mm256_min_epu16(_mm256_max_epi16(_mm256_abs_epi16(a), _mm256_abs_epi16(b)), _mm256_set1_epi16(MOST_SIZE));
}

TIT_LANE_INLINE __m256i load_table(const uint8_t *table) {
    return _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)table));
}

/* One number of every lane, for column x. True when words have to be loaded before the next step. */
TIT_LANE_INLINE bool step(reader *r, const level_channel *c, near_lanes *n, int16_t *here, const int16_t *above,
                          uint32_t x, row_kind kind, __m256i widths) {
    const __m256i next_up = load_lanes(above + (size_t)(x + 1U) * kind.lanes, kind.lanes);
    __m256i up_right = next_up;
    if (kind.is_top) {
        n->up = n->corner = up_right = n->left;
    }
    const __m256i down = _mm256_sub_epi16(n->corner, n->up);
    const __m256i inner = steepest(_mm256_sub_epi16(n->left, n->corner), down);
    const __m256i outer = steepest(_mm256_sub_epi16(n->up, up_right), _mm256_sub_epi16(n->left, n->left_left));
    /* The upper bytes of these say what a size of 0 does, and that is nothing. */
    const __m256i cells = _mm256_add_epi16(_mm256_shuffle_epi8(load_table(c->inner), inner),
                                           _mm256_shuffle_epi8(load_table(c->outer), outer));
    const __m256i tables = _mm256_slli_epi16(_mm256_shuffle_epi8(load_table(c->places), cells), ANSWER_BITS);
    __m256i answers = look_up(r, c->answers, tables, kind.lanes);

    const __m256i zero = _mm256_setzero_si256();
    __m256i active = _mm256_cmpeq_epi16(r->copied, zero);
    __m256i taken = _mm256_set1_epi16(1);
    __m256i is_behind = zero;
    if (kind.may_end) {
        is_behind = _mm256_cmpgt_epi16(_mm256_set1_epi16((int16_t)(x + 1U)), widths);
        active = _mm256_andnot_si256(is_behind, active);
        taken = _mm256_andnot_si256(is_behind, taken);
    }
    answers = _mm256_and_si256(answers, active);
    r->copied = _mm256_subs_epu16(r->copied, taken);
    const __m256i lengths = _mm256_and_si256(answers, _mm256_set1_epi16((1 << LENGTH_BITS) - 1));
    __m256i numbers = _mm256_srai_epi16(answers, LENGTH_BITS);
    const __m256i begins = _mm256_cmpgt_epi16(numbers, _mm256_set1_epi16(COPY - 1));
    r->copied =
        _mm256_or_si256(r->copied, _mm256_and_si256(begins, _mm256_and_si256(numbers, _mm256_set1_epi16(COPY - 1))));
    numbers = _mm256_blendv_epi8(r->last, numbers, _mm256_andnot_si256(begins, active));
    __m256i unknown = _mm256_and_si256(_mm256_cmpeq_epi16(lengths, zero), active);
    unknown = (kind.lanes == LANES) ? unknown : _mm256_zextsi128_si256(_mm256_castsi256_si128(unknown));
    const uint32_t missing = (uint32_t)_mm256_movemask_epi8(unknown);
    if (__builtin_expect(missing != 0U, 0)) {
        const __m128i each = _mm_packs_epi16(_mm256_castsi256_si128(unknown), _mm256_extracti128_si256(unknown, 1));
        numbers = read_rare(r, c, cells, (uint32_t)_mm_movemask_epi8(each), numbers);
    }
    r->last = numbers;
    r->used = _mm256_add_epi16(r->used, lengths);
    __m256i wide[4];
    widen(lengths, wide);
    for (uint32_t i = 0; i < 4U; ++i) {
        r->words[i] = _mm256_srlv_epi64(r->words[i], wide[i]);
    }

    const __m256i sloped = _mm256_sub_epi16(n->left, down);
    const __m256i guess =
        _mm256_max_epi16(_mm256_min_epi16(sloped, _mm256_max_epi16(n->left, n->up)), _mm256_min_epi16(n->left, n->up));
    /* Behind the end of a row or group nothing is added, so that samples there stay small. */
    const __m256i sample = _mm256_add_epi16(guess, kind.may_end ? _mm256_andnot_si256(is_behind, numbers) : numbers);
    r->largest = _mm256_max_epi16(r->largest, _mm256_abs_epi16(sample));
    store_lanes(here + (size_t)x * kind.lanes, sample, kind.lanes);
    n->left_left = n->left;
    n->left = sample;
    n->corner = n->up;
    n->up = next_up;
    return missing != 0U;
}

/* Widths of the lanes in a row, and the narrowest and widest of them. */
typedef struct row_widths {
    uint16_t of[LANES];
    uint32_t narrowest;
    uint32_t widest;
} row_widths;

TIT_LANE_INLINE void read_row(reader *all, const level_channel *c, int16_t *here, const int16_t *above,
                              const row_widths *w, uint32_t lanes, bool is_top) {
    const row_kind inside = {.lanes = lanes, .is_top = is_top};
    const row_kind outside = {.lanes = lanes, .is_top = is_top, .may_end = true};
    const __m256i widths = _mm256_loadu_si256((const __m256i *)(const void *)w->of);
    reader local = *all; /* a copy that nothing else points to stays in registers */
    reader *r = &local;
    near_lanes n;
    n.up = is_top ? _mm256_setzero_si256() : load_lanes(above, lanes);
    n.left = n.left_left = n.corner = n.up;
    r->copied = _mm256_or_si256(r->copied, r->vacant);
    refill(r, lanes);
    (void)step(r, c, &n, here, above, 0U, outside, widths);
    n.left_left = n.left;
    for (uint32_t x = 1; x < w->widest;) {
        bool is_empty = false;
        refill(r, lanes);
        if (x + STEPS <= w->narrowest) {
            for (uint32_t i = 0; i < STEPS && !is_empty; ++i) {
                is_empty = step(r, c, &n, here, above, x, inside, widths);
                x += 1U;
            }
        } else {
            for (uint32_t i = 0; i < STEPS && x < w->widest && !is_empty; ++i) {
                is_empty = step(r, c, &n, here, above, x, outside, widths);
                x += 1U;
            }
        }
    }
    *all = local;
}

/* These are compiled apart, so that the many steps of each ask for nothing. */
TIT_AVX2 static __attribute__((noinline)) void read_top_row(reader *r, const level_channel *c, int16_t *here,
                                                            const row_widths *w, uint32_t lanes) {
    read_row(r, c, here, here, w, lanes, true);
}

TIT_AVX2 static __attribute__((noinline)) void read_full_row(reader *r, const level_channel *c, int16_t *here,
                                                             const int16_t *above, const row_widths *w) {
    read_row(r, c, here, above, w, LANES, false);
}

TIT_AVX2 static __attribute__((noinline)) void read_half_row(reader *r, const level_channel *c, int16_t *here,
                                                             const int16_t *above, const row_widths *w) {
    read_row(r, c, here, above, w, TIT_LANES, false);
}

/* Lanes of groups that are lower than others have a width of 0 below them. */
static row_widths widths_at(const uint32_t *widths, const uint32_t *heights, uint32_t lanes, uint32_t y) {
    row_widths w = {.narrowest = UINT32_MAX};
    for (uint32_t i = 0; i < lanes; ++i) {
        const uint32_t width = (y < heights[i]) ? widths[i] : 0U;
        w.of[i] = (uint16_t)width;
        w.widest = (width > w.widest) ? width : w.widest;
        w.narrowest = (width < w.narrowest) ? width : w.narrowest;
    }
    return w;
}

TIT_AVX2 static titellus_status read_channels(tit_guard *guard, const tit_level_plan *plan, reader *r,
                                              tit_lane_batch *b, const uint32_t *widths, const uint32_t *heights) {
    const uint32_t lanes = b->lanes;
    for (uint32_t c = 0; c < plan->channels; ++c) {
        if (!tit_guard_spend(guard, (uint64_t)b->width * b->height * lanes)) {
            return tit_guard_status(guard);
        }
        for (uint32_t y = 0; y < b->height; ++y) {
            int16_t *here = b->samples + c * b->channel + y * b->row;
            const row_widths w = widths_at(widths, heights, lanes, y);
            if (y == 0U) {
                read_top_row(r, &plan->of[c], here, &w, lanes);
            } else if (lanes == LANES) {
                read_full_row(r, &plan->of[c], here, here - b->row, &w);
            } else {
                read_half_row(r, &plan->of[c], here, here - b->row, &w);
            }
            /* What stands to the upper right of the last column is what stands above it. */
            for (uint32_t i = 0; i < lanes; ++i) {
                here[(size_t)widths[i] * lanes + i] = here[(size_t)(widths[i] - 1U) * lanes + i];
            }
        }
    }
    return TITELLUS_OK;
}

/* Marks the lanes whose streams fit what they were read as. */
static void check_lanes(const reader *r, tit_lane_batch *b) {
    lane_lists l;
    memcpy(l.places, r->places, sizeof l.places);
    memcpy(l.used, &r->used, sizeof l.used);
    memcpy(l.largest, &r->largest, sizeof l.largest);
    for (uint32_t i = 0; i < b->count; ++i) {
        const uint32_t end = r->sources[i / TIT_LANES].ends[i % TIT_LANES];
        b->done[i] = b->done[i] && l.places[i] + l.used[i] <= end && l.largest[i] <= LARGEST;
    }
}

titellus_status tit_levels_read(const tit_frame_context *c, const tit_read_frame *frame, const tit_lane_plan *plan,
                                tit_lane_batch *b) {
    tit_lane_stream streams[LANES] = {{0}};
    uint32_t widths[LANES];
    uint32_t heights[LANES];
    uint16_t vacant[LANES];
    bool is_any = false;
    memset(vacant, 0xFF, sizeof vacant);
    b->lanes = (b->count > TIT_LANES) ? (uint32_t)LANES : (uint32_t)TIT_LANES;
    for (uint32_t i = 0; i < b->count; ++i) {
        b->done[i] = tit_lane_open(c, frame, plan, b->groups[i], &b->colour_types[i], &streams[i]);
        if (b->done[i]) {
            const tit_area a = tit_area_of_group(&frame->header, b->groups[i]);
            widths[i] = a.width;
            heights[i] = a.height;
            vacant[i] = 0U;
            b->width = (a.width > b->width) ? a.width : b->width;
            b->height = (a.height > b->height) ? a.height : b->height;
            is_any = true;
        }
    }
    titellus_status status = tit_guard_status(c->guard);
    if (!is_any || status != TITELLUS_OK) {
        return status;
    }
    for (uint32_t i = 0; i < LANES; ++i) {
        widths[i] = (vacant[i] == 0U) ? widths[i] : b->width;
        heights[i] = (vacant[i] == 0U) ? heights[i] : b->height;
    }
    tit_lane_source sources[HALVES] = {{0}};
    tit_lane_state states[HALVES];
    memset(states, 0, sizeof states);
    const bool is_joined =
        tit_lane_streams_join(c->guard, streams, &sources[0], &states[0]) &&
        (b->lanes == TIT_LANES || tit_lane_streams_join(c->guard, streams + TIT_LANES, &sources[1], &states[1]));
    if (is_joined && tit_lane_reserve(c->guard, b, plan->channels, 0U) != NULL) {
        reader r;
        memset(&r, 0, sizeof r);
        r.sources = sources;
        r.codes = plan->levels->codes;
        memcpy(&r.vacant, vacant, sizeof r.vacant);
        r.places[0] = states[0].places;
        r.places[1] = states[1].places;
        status = read_channels(c->guard, plan->levels, &r, b, widths, heights);
        check_lanes(&r, b);
    } else {
        memset(b->done, 0, sizeof b->done);
        b->height = 0;
        status = tit_guard_status(c->guard);
    }
    tit_guard_free(c->guard, sources[0].data);
    tit_guard_free(c->guard, sources[1].data);
    return status;
}

#endif
