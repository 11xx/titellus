#include "photo_pairs_plan.h"

#include "memory.h"

enum {
    SEEN_WEIGHT = 16, /* beside which a rare token that was not seen counts 1 */
    COMMON_CHIEFS = 14, /* of numbers below 1 << 9, whose codes should be short */
    COMMON_SHARE = 1000, /* so each of them counts at least this part of what was seen of its level */
    RARE_SHARE = 8192, /* a cell seen less often than this leaves its pairs to the lists of groups */
    FEW_CELLS = 4, /* of other pairs, where there are not many */
    OTHER_COST = 14, /* bits for a pair in such a list, as a guess */

    LEAST_COPY = 3,
    MOST_STEPS = 256, /* of the order, as numbers and copies */
    FARTHEST_COPY = 10, /* its distance as a power of two */
    NEAR_DISTANCES = 120, /* numbers of the format for distances, in front of those that say them plainly */

    CODE_PALETTE = 0, /* the first of two */
    CODE_CHIEF = 2,
    CODE_PAIRS = CODE_CHIEF + TIT_PAIR_LEVELS,
    CODE_NOTHING = CODE_PAIRS + TIT_PAIR_LEVELS, /* whose only number takes no bits */
    CODE_DISTANCE,
    CODES,

    DISTANCE_TOKENS = 1024,
    PAIR_SYMBOLS = 2 * TIT_PAIR_TOKENS,
    ZERO_TOKEN = 20, /* of the pair of two zeros */
};

const tit_uint_config tit_chief_config = {.split = 3, .msb = 0, .lsb = 0};
const tit_uint_config tit_pair_config = {.split = TIT_PAIR_SPLIT_BITS, .msb = TIT_PAIR_RING_BITS, .lsb = 0};

/*
 * Files hold twice the number of a pair, as for all numbers that are not below 0, and so twice the token. But two zeros
 * are written as the place -1, where every palette has them. Without a place outside the palette, some readers take its
 * numbers for whole ones instead of adding them to a guess.
 */
static const tit_uint_config doubled_config = {.split = TIT_PAIR_SPLIT_BITS + 1, .msb = TIT_PAIR_RING_BITS, .lsb = 1};
static const tit_uint_config step_config = {.split = 4, .msb = 2, .lsb = 0};
static const tit_uint_config length_config = {.split = 0, .msb = 0, .lsb = 0};
static const tit_uint_config distance_config = {.split = 8, .msb = 4, .lsb = 4};

/* A part of a row of the order: a number, or a copy when distance is not 0. */
typedef struct order_step {
    uint32_t value; /* of the number, or the length */
    uint32_t distance;
} order_step;

typedef struct order_row {
    order_step steps[MOST_STEPS];
    uint32_t count;
} order_row;

typedef struct plan_maker {
    tit_code_scratch scratch;
    tit_tree tree;
    uint8_t map[TIT_TREE_LEAVES + 1];
    order_row order[2];
    uint32_t step_freq[2][TIT_STEP_TOKENS];
    uint32_t chief_freq[TIT_PAIR_LEVELS][TIT_CHIEF_TOKENS];
    uint32_t pair_freq[TIT_PAIR_LEVELS][PAIR_SYMBOLS];
    uint32_t distance_freq[DISTANCE_TOKENS];
    tit_prefix_code chief[TIT_PAIR_LEVELS][TIT_CHIEF_TOKENS];
    tit_prefix_code pairs[TIT_PAIR_LEVELS][PAIR_SYMBOLS];
    tit_prefix_code distances[DISTANCE_TOKENS];
} plan_maker;

static uint32_t match(const int32_t *steps, uint32_t at, uint32_t distance) {
    uint32_t length = 0;
    while (at + length < TIT_PAIRS && steps[at + length] == steps[at + length - distance]) {
        length += 1U;
    }
    return length;
}

/*
 * Finds what repeats in a row of the order. As its cells have powers of two for their sizes, so have all distances.
 * The first number is what the row begins with less a guess.
 */
static void take_steps(order_row *row, const int16_t *values, int16_t guess) {
    int32_t steps[TIT_PAIRS];
    for (uint32_t i = 0; i < TIT_PAIRS; ++i) {
        steps[i] = values[i] - ((i > 0U) ? values[i - 1U] : guess);
    }
    row->count = 0;
    for (uint32_t i = 0; i < TIT_PAIRS;) {
        order_step best = {.value = 0U};
        for (uint32_t d = 1U; d <= 1U << FARTHEST_COPY && d <= i; d *= 2U) {
            const uint32_t length = match(steps, i, d);
            if (length > best.value) {
                best = (order_step){.value = length, .distance = d};
            }
        }
        if (best.value < LEAST_COPY) {
            best = (order_step){.value = tit_pack_signed(steps[i])};
        }
        assert(row->count < MOST_STEPS);
        row->steps[row->count++] = best;
        i += (best.distance > 0U) ? best.value : 1U;
    }
}

static tit_token length_token(uint32_t length) {
    tit_token t = tit_tokenize(length_config, length - LEAST_COPY);
    t.token += TIT_STEP_FIRST_LENGTH;
    return t;
}

static tit_token distance_token(uint32_t distance) {
    return tit_tokenize(distance_config, distance - 1U + NEAR_DISTANCES);
}

static void make_order(plan_maker *m) {
    enum { ORDER_WEIGHT = 8 };
    int16_t rows[2][TIT_PAIRS];
    tit_pair_list(rows[0], rows[1]);
    m->distance_freq[distance_token(1U).token] = 1U;
    for (uint32_t k = 0; k < 2U; ++k) {
        for (uint32_t v = 0; v < 4U * TIT_PHOTO_NUMBERS; ++v) {
            m->step_freq[k][tit_tokenize(step_config, v).token] = 1U;
        }
        for (uint32_t length = LEAST_COPY; length <= TIT_PAIR_OTHERS; ++length) {
            m->step_freq[k][length_token(length).token] = 1U;
        }
        take_steps(&m->order[k], rows[k], (k > 0U) ? rows[0][0] : (int16_t)0);
        for (uint32_t i = 0; i < m->order[k].count; ++i) {
            const order_step s = m->order[k].steps[i];
            const tit_token t = (s.distance > 0U) ? length_token(s.value) : tit_tokenize(step_config, s.value);
            m->step_freq[k][t.token] += ORDER_WEIGHT;
            if (s.distance > 0U) {
                m->distance_freq[distance_token(s.distance).token] += 1U;
            }
        }
    }
}

static void put_token(tit_bits *out, const tit_prefix_code *codes, tit_token t) {
    tit_put(out, codes[t.token].bits | (uint64_t)t.extra << codes[t.token].len, codes[t.token].len + t.extra_bits);
}

static bool put_order(tit_pair_plan *plan, const plan_maker *m, uint32_t k) {
    tit_bits *out = &plan->order[k];
    if (!tit_bits_reserve(out, (size_t)m->order[k].count * 8U + TIT_BITS_SLACK)) {
        return false;
    }
    for (uint32_t i = 0; i < m->order[k].count; ++i) {
        const order_step s = m->order[k].steps[i];
        if (s.distance > 0U) {
            put_token(out, plan->steps[k], length_token(s.value));
            put_token(out, m->distances, distance_token(s.distance));
        } else {
            put_token(out, plan->steps[k], tit_tokenize(step_config, s.value));
        }
    }
    return true;
}

void tit_pair_put_step(tit_bits *out, const tit_pair_plan *plan, uint32_t row, int32_t step) {
    put_token(out, plan->steps[row], tit_tokenize(step_config, tit_pack_signed(step)));
}

void tit_pair_put_rest(tit_bits *out, const tit_pair_plan *plan, uint32_t row, uint32_t count) {
    if (count <= LEAST_COPY) {
        for (uint32_t i = 0; i < count; ++i) {
            tit_pair_put_step(out, plan, row, 0);
        }
        return;
    }
    tit_pair_put_step(out, plan, row, 0);
    put_token(out, plan->steps[row], length_token(count - 1U));
    tit_put(out, plan->distance.bits, plan->distance.len);
}

static uint32_t symbol_of(uint32_t token) {
    return (token == ZERO_TOKEN) ? 1U : 2U * token;
}

static uint32_t sum(const uint32_t *counts, uint32_t count) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        total += counts[i];
    }
    return total;
}

static void weigh(plan_maker *m, const tit_pair_counts *counts, uint32_t other_cells) {
    for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
        const uint32_t chiefs = sum(counts->chief[k], TIT_CHIEF_TOKENS) * SEEN_WEIGHT + TIT_CHIEF_TOKENS;
        for (uint32_t t = 0; t < TIT_CHIEF_TOKENS; ++t) {
            const uint32_t least = (t < COMMON_CHIEFS) ? chiefs / COMMON_SHARE + 1U : 1U;
            const uint32_t seen = counts->chief[k][t] * SEEN_WEIGHT;
            m->chief_freq[k][t] = (seen < least) ? least : seen;
        }
        const uint32_t pairs = sum(counts->pairs[k], TIT_PAIR_TOKENS) * SEEN_WEIGHT;
        for (uint32_t t = 0; t < TIT_PAIR_CELLS + other_cells; ++t) {
            const uint32_t seen = counts->pairs[k][t] * SEEN_WEIGHT;
            const uint32_t least = (t < TIT_PAIR_CELLS && t != ZERO_TOKEN) ? 0U : pairs / COMMON_SHARE + 1U;
            m->pair_freq[k][symbol_of(t)] = (seen < least) ? least : (seen < pairs / RARE_SHARE) ? 0U : seen;
        }
    }
}

static uint32_t word_of(tit_prefix_code code, tit_token t) {
    return (code.len + t.extra_bits) << TIT_WORD_SHIFT | t.extra << code.len | code.bits;
}

/* Lists the words of all numbers and pairs, and counts what those that were seen cost. */
static void make_words(tit_pair_plan *plan, const plan_maker *m, const tit_pair_counts *counts) {
    static const tit_token first = {0};
    int16_t rows[2][TIT_PAIRS];
    tit_pair_list(rows[0], rows[1]);
    plan->pairs[TIT_PAIR_FAR] = TIT_WORD_RARE;
    for (uint32_t v = 0; v < TIT_PHOTO_NUMBERS; ++v) {
        const tit_token t = tit_tokenize(tit_chief_config, v);
        const uint32_t rare = (v < TIT_CHIEF_COMMON) ? 0U : TIT_WORD_RARE;
        for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
            plan->chief[k << TIT_PHOTO_NUMBER_BITS | v] = word_of(m->chief[k][t.token], t) | rare;
        }
    }
    for (uint32_t i = 0; i < TIT_PAIRS; ++i) {
        const tit_token t = tit_tokenize(tit_pair_config, i);
        const uint32_t symbol = symbol_of(t.token);
        const uint32_t place = tit_pair_place(rows[0][i], rows[1][i]);
        for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
            plan->pairs[k << TIT_PAIR_PLACE_BITS | place] =
                (m->pair_freq[k][symbol] > 0U) ? word_of(m->pairs[k][symbol], t) : TIT_WORD_RARE;
        }
    }
    for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
        for (uint32_t i = 0; i < plan->other_pairs >> TIT_PAIR_OTHER_BITS; ++i) {
            plan->others[k][i] = word_of(m->pairs[k][symbol_of(TIT_PAIR_CELLS + i)], first);
        }
        for (uint32_t t = 0; t < TIT_CHIEF_TOKENS; ++t) {
            const uint32_t raw = (t < 1U << tit_chief_config.split) ? 0U : t - (1U << tit_chief_config.split) + 3U;
            plan->cost += (uint64_t)counts->chief[k][t] * (m->chief[k][t].len + raw);
        }
        for (uint32_t t = 0; t < TIT_PAIR_TOKENS; ++t) {
            const bool is_other = t >= TIT_PAIR_CELLS || m->pair_freq[k][symbol_of(t)] == 0U;
            const tit_prefix_code code = m->pairs[k][symbol_of(is_other ? (uint32_t)TIT_PAIR_CELLS : t)];
            const uint32_t raw = is_other ? TIT_PAIR_OTHER_BITS + OTHER_COST : tit_pair_cell_of(t).bits;
            plan->cost += (uint64_t)counts->pairs[k][t] * (code.len + raw);
        }
    }
}

/* Asks for slopes until it is known on which level the largest one is. */
typedef struct slope_asker {
    tit_tree *tree;
    const uint32_t *leaves; /* for each level */
} slope_asker;

/* The place of a slope among all limits with either sign is known to be one from first to last. */
static uint32_t ask_slope(const slope_asker *a, uint32_t slope, uint32_t largest, uint32_t first, uint32_t last) {
    static const tit_property slopes[] = {TIT_UP_SLOPE, TIT_RIGHT_SLOPE, TIT_UPPER_SLOPE};
    enum { LIMITS = TIT_PAIR_LEVELS - 1, SLOPES = sizeof slopes / sizeof *slopes };
    if (first == last) {
        const uint32_t level = (first > LIMITS) ? first - LIMITS : LIMITS - first;
        const uint32_t most = (level > largest) ? level : largest;
        return (slope + 1U < SLOPES) ? ask_slope(a, slope + 1U, most, 0U, 2U * LIMITS) : a->leaves[most];
    }
    const uint32_t middle = (first + last + 1U) / 2U;
    const int32_t threshold = (middle > LIMITS) ? tit_pair_slope_limits[middle - LIMITS - 1U]
                                                : -(int32_t)tit_pair_slope_limits[LIMITS - middle] - 1;
    const uint32_t below = ask_slope(a, slope, largest, first, middle - 1U);
    const uint32_t above = ask_slope(a, slope, largest, middle, last);
    return tit_ask(a->tree, slopes[slope], threshold, below, above);
}

/*
 * The channels are the palette with so many pairs, the chief one, and the pairs. What some readers take for a part of
 * the palette behind the pairs is always 0. The root has to be the first node.
 */
static void build_tree(tit_tree *tree, uint32_t listed) {
    tree->count = 0;
    (void)tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, 0U);
    const uint32_t row0 = tit_add_leaf(tree, TIT_PREDICT_LEFT, 0, CODE_PALETTE);
    const uint32_t row1 = tit_add_leaf(tree, TIT_PREDICT_LEFT, 0, CODE_PALETTE + 1U);
    const uint32_t nothing = tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, CODE_NOTHING);
    const uint32_t rows = tit_ask(tree, TIT_ROW, 0, row0, row1);
    const uint32_t palette = tit_ask(tree, TIT_COLUMN, (int32_t)listed - 1, rows, nothing);
    uint32_t leaves[TIT_PAIR_LEVELS];
    for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
        leaves[k] = tit_add_leaf(tree, TIT_PREDICT_GRADIENT, 0, (uint8_t)(CODE_CHIEF + k));
    }
    const slope_asker slopes = {.tree = tree, .leaves = leaves};
    const uint32_t chief = ask_slope(&slopes, 0U, 0U, 0U, 2U * (TIT_PAIR_LEVELS - 1U));
    uint32_t pairs = tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, CODE_PAIRS);
    for (uint32_t k = 1; k < TIT_PAIR_LEVELS; ++k) {
        const uint32_t above = tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, (uint8_t)(CODE_PAIRS + k));
        const tit_property error = (tit_property)(TIT_BEFORE + 2);
        pairs = tit_ask(tree, error, tit_pair_error_limits[k - 1U], pairs, above);
    }
    /* No group has such a row. Some readers take a tree that asks for another channel alone to ask for nothing. */
    pairs = tit_ask(tree, TIT_ROW, INT16_MAX, pairs, nothing);
    const uint32_t pixels = tit_ask(tree, TIT_CHANNEL, 1, chief, pairs);
    tree->nodes[0] = tree->nodes[tit_ask(tree, TIT_CHANNEL, 0, palette, pixels)];
}

/* Says that there are copies, by which symbols, and how their lengths become tokens and raw bits. */
static bool put_copy_header(tit_bits *out) {
    if (!tit_bits_reserve(out, 8U)) {
        return false;
    }
    tit_put(out, 1U, 1U);
    static_assert(TIT_STEP_FIRST_LENGTH == 512, "as the file says");
    tit_put(out, 1U, 2U); /* lengths from symbol 512 on */
    tit_put(out, 0U, 2U); /* and from 3 on */
    return tit_put_uint_config(out, length_config, 8U);
}

/* One of the codes: how many symbols are counted, how numbers become them, and how they are written. */
typedef struct code_view {
    const uint32_t *freq;
    const tit_prefix_code *codes;
    uint32_t tokens;
    tit_uint_config config;
} code_view;

static bool put_codes(tit_bits *out, const code_view views[CODES], tit_code_scratch *scratch) {
    bool ok = tit_bits_reserve(out, 8U);
    if (ok) {
        tit_put(out, 1U, 1U); /* prefix codes */
    }
    for (uint32_t i = 0; ok && i < CODES; ++i) {
        ok = tit_put_uint_config(out, views[i].config, TIT_MAX_CODE_BITS);
    }
    for (uint32_t i = 0; ok && i < CODES; ++i) {
        ok = tit_put_alphabet_size(out, tit_alphabet_size(views[i].freq, views[i].tokens));
    }
    for (uint32_t i = 0; ok && i < CODES; ++i) {
        const uint32_t size = tit_alphabet_size(views[i].freq, views[i].tokens);
        ok = tit_put_code(out, views[i].freq, views[i].codes, size, scratch);
    }
    return ok;
}

static bool make_tables(tit_pair_plan *plan, plan_maker *m) {
    static const uint32_t once = 1U;
    static const tit_prefix_code no_bits = {0};
    code_view views[CODES];
    for (uint32_t k = 0; k < 2U; ++k) {
        tit_build_code(m->step_freq[k], TIT_STEP_TOKENS, plan->steps[k], &m->scratch);
        views[CODE_PALETTE + k] = (code_view){m->step_freq[k], plan->steps[k], TIT_STEP_TOKENS, step_config};
    }
    for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
        tit_build_short_code(m->chief_freq[k], TIT_CHIEF_TOKENS, TIT_CHIEF_CODE_BITS, m->chief[k], &m->scratch);
        tit_build_short_code(m->pair_freq[k], PAIR_SYMBOLS, TIT_PAIR_CODE_BITS, m->pairs[k], &m->scratch);
        views[CODE_CHIEF + k] = (code_view){m->chief_freq[k], m->chief[k], TIT_CHIEF_TOKENS, tit_chief_config};
        views[CODE_PAIRS + k] = (code_view){m->pair_freq[k], m->pairs[k], PAIR_SYMBOLS, doubled_config};
    }
    tit_build_code(m->distance_freq, DISTANCE_TOKENS, m->distances, &m->scratch);
    views[CODE_NOTHING] = (code_view){&once, &no_bits, 1U, step_config};
    plan->distance = m->distances[distance_token(1U).token];
    views[CODE_DISTANCE] = (code_view){m->distance_freq, m->distances, DISTANCE_TOKENS, distance_config};
    build_tree(&m->tree, TIT_PAIRS + plan->other_pairs);
    uint32_t leaves = 0;
    if (!tit_put_tree(&plan->tables, &m->tree, m->map, &leaves, &m->scratch) || !put_copy_header(&plan->tables)) {
        return false;
    }
    m->map[leaves] = CODE_DISTANCE;
    return tit_put_context_map(&plan->tables, m->map, leaves + 1U, &m->scratch) &&
           put_codes(&plan->tables, views, &m->scratch);
}

tit_pair_plan *tit_pair_plan_open(const tit_pair_counts *counts, bool has_many) {
    tit_pair_plan *plan = tit_new_zeroed(1U, sizeof *plan);
    plan_maker *m = tit_new_zeroed(1U, sizeof *m);
    bool ok = plan != NULL && m != NULL;
    if (ok) {
        const uint32_t other_cells = has_many ? (uint32_t)TIT_PAIR_OTHER_CELLS : (uint32_t)FEW_CELLS;
        plan->other_pairs = other_cells << TIT_PAIR_OTHER_BITS;
        make_order(m);
        weigh(m, counts, other_cells);
        ok = make_tables(plan, m);
    }
    if (ok) {
        make_words(plan, m, counts);
        ok = put_order(plan, m, 0U) && put_order(plan, m, 1U);
    }
    tit_drop(m);
    if (!ok) {
        tit_pair_plan_close(plan);
        return NULL;
    }
    return plan;
}

void tit_pair_plan_close(tit_pair_plan *plan) {
    if (plan != NULL) {
        tit_drop(plan->tables.data);
        tit_drop(plan->order[0].data);
        tit_drop(plan->order[1].data);
        tit_drop(plan);
    }
}
