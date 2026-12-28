#include "photo_fixed_plan.h"

#include "memory.h"

enum {
    SEEN_WEIGHT = 16, /* beside which a rare token that was not seen counts 1 */
    COMMON_TOKENS = 13, /* of numbers below 1 << 8, whose codes should be short */
    COMMON_SHARE = 400, /* so each of them counts at least this part of what was seen of its level */
};

const tit_uint_config tit_fixed_config = {.split = 3, .msb = 0, .lsb = 0};

static uint32_t count_zeros(const tit_fixed_row *row, uint32_t from, uint32_t to) {
    uint32_t x = from;
    while (x < to && row->errors[x] == 0) {
        x += 1U;
    }
    return x - from;
}

static void count_numbers(tit_fixed_counts counts, const tit_fixed_row *row, uint32_t from, uint32_t to) {
    for (uint32_t x = from; x < to; ++x) {
        counts[row->levels[x]][tit_tokenize(tit_fixed_config, tit_pack_signed(row->errors[x])).token] += 1U;
    }
}

void tit_fixed_count(tit_fixed_counts counts, const tit_fixed_row *row, uint32_t width) {
    uint32_t done = 0;
    for (uint32_t x = 0; x + TIT_FIXED_RUN <= width; x += TIT_FIXED_RUN) {
        if (x < done || count_zeros(row, x, x + TIT_FIXED_RUN) < TIT_FIXED_RUN) {
            continue;
        }
        const uint32_t end = x + count_zeros(row, x, width);
        const uint32_t first = (x > 0U && row->errors[x - 1U] == 0) ? x : x + 1U;
        count_numbers(counts, row, done, first);
        counts[row->levels[first]][TIT_FIXED_NUMBER_TOKENS + tit_fixed_copy_token(end - first)] += 1U;
        done = end;
    }
    count_numbers(counts, row, done, width);
}

void tit_fixed_make_codes(tit_fixed_channel *plan, tit_fixed_counts counts, tit_code_scratch *scratch) {
    for (uint32_t k = 0; k < TIT_FIXED_LEVELS; ++k) {
        const uint32_t *seen = counts[k];
        uint32_t total = 0;
        for (uint32_t t = 0; t < TIT_FIXED_SYMBOLS; ++t) {
            total += seen[t] * SEEN_WEIGHT + 1U;
        }
        for (uint32_t t = 0; t < TIT_FIXED_SYMBOLS; ++t) {
            const uint32_t least = (t < COMMON_TOKENS) ? total / COMMON_SHARE + 1U : 1U;
            const uint32_t weight = seen[t] * SEEN_WEIGHT;
            plan->freq[k][t] = (weight < least) ? least : weight;
        }
        const tit_prefix_code *prefix = plan->prefix[k];
        tit_build_code(plan->freq[k], TIT_FIXED_SYMBOLS, plan->prefix[k], scratch);
        for (uint32_t t = 0; t < TIT_FIXED_NUMBER_TOKENS; ++t) {
            const bool is_short = t < COMMON_TOKENS && prefix[t].len <= ((t < 1U << tit_fixed_config.split) ? 8U : 7U);
            plan->lengths[k][t] = is_short ? (uint8_t)prefix[t].len : TIT_FIXED_RARE;
            plan->codes[k][t] = is_short ? (uint8_t)prefix[t].bits : 0U;
        }
    }
}

/* Two slopes of which the steeper one is on a level when it is steeper than the limit of the one before it. */
typedef struct slope_pair {
    tit_property slopes[2];
    const uint8_t *limits;
    uint32_t count; /* of limits */
} slope_pair;

/* The threshold between a level with its sign, counted from the steepest one below 0, and the one before it. */
static int32_t threshold_at(const slope_pair *pair, uint32_t level) {
    return (level > pair->count) ? pair->limits[level - pair->count - 1U]
                                 : -(int32_t)pair->limits[pair->count - level] - 1;
}

/* Asks which of the levels first to last a slope is on, by halves, and then for the other slope unless it was that. */
static uint32_t ask_slope(tit_tree *tree, const slope_pair *pair, const uint32_t *parts, uint32_t slope,
                          uint32_t steepest, uint32_t first, uint32_t last) {
    if (first == last) {
        const uint32_t level = (first > pair->count) ? first - pair->count : pair->count - first;
        const uint32_t most = (level > steepest) ? level : steepest;
        return (slope == 0U) ? ask_slope(tree, pair, parts, 1U, most, 0U, 2U * pair->count) : parts[most];
    }
    const uint32_t middle = (first + last + 1U) / 2U;
    const uint32_t below = ask_slope(tree, pair, parts, slope, steepest, first, middle - 1U);
    const uint32_t above = ask_slope(tree, pair, parts, slope, steepest, middle, last);
    return tit_ask(tree, pair->slopes[slope], threshold_at(pair, middle), below, above);
}

static uint32_t ask_levels(tit_tree *tree, const slope_pair *pair, const uint32_t *parts) {
    return ask_slope(tree, pair, parts, 0U, 0U, 0U, 2U * pair->count);
}

/* Questions for the channels, the last of them first. The root has to be the first node. */
static void build_tree(tit_tree *tree, uint32_t channels) {
    static const slope_pair inner = {{TIT_LEFT_SLOPE, TIT_UP_SLOPE}, tit_inner_limits, TIT_INNER_LIMITS};
    static const slope_pair outer = {{TIT_RIGHT_SLOPE, TIT_OUTER_SLOPE}, tit_outer_limits, TIT_OUTER_LIMITS};
    tree->count = 0;
    (void)tit_add_leaf(tree, TIT_PREDICT_ZERO, 0, 0U);
    uint32_t root = 0;
    for (uint32_t c = 0; c < channels; ++c) {
        uint32_t leaves[TIT_FIXED_LEVELS];
        for (uint32_t k = 0; k < TIT_FIXED_LEVELS; ++k) {
            leaves[k] = tit_add_leaf(tree, TIT_PREDICT_GRADIENT, 0, (uint8_t)(c * TIT_FIXED_LEVELS + k));
        }
        uint32_t parts[TIT_OUTER_LIMITS + 1];
        for (uint32_t i = 0; i <= TIT_OUTER_LIMITS; ++i) {
            parts[i] = ask_levels(tree, &inner, leaves + i);
        }
        const uint32_t part = ask_levels(tree, &outer, parts);
        root = (c == 0U) ? part : tit_ask(tree, TIT_CHANNEL, (int32_t)c - 1, root, part);
    }
    tree->nodes[0] = tree->nodes[root];
}

/* What says how far back a copy reaches has a code of its own, whose only symbol stands for the pixel before. */
static bool put_codes(tit_bits *out, const tit_fixed_channel *channels, uint32_t count, tit_code_scratch *scratch) {
    static const uint32_t left_only[] = {0U, 1U};
    static const tit_prefix_code no_bits[2] = {{0}};
    bool ok = tit_bits_reserve(out, 8U);
    if (ok) {
        tit_put(out, 1U, 1U); /* prefix codes */
    }
    for (uint32_t c = 0; c < count; ++c) {
        for (uint32_t k = 0; ok && k < TIT_FIXED_LEVELS; ++k) {
            ok = tit_put_uint_config(out, tit_fixed_config, TIT_MAX_CODE_BITS);
        }
    }
    ok = ok && tit_put_uint_config(out, tit_fixed_config, TIT_MAX_CODE_BITS);
    for (uint32_t c = 0; c < count; ++c) {
        for (uint32_t k = 0; ok && k < TIT_FIXED_LEVELS; ++k) {
            ok = tit_put_alphabet_size(out, TIT_FIXED_SYMBOLS);
        }
    }
    ok = ok && tit_put_alphabet_size(out, 2U);
    for (uint32_t c = 0; c < count; ++c) {
        for (uint32_t k = 0; ok && k < TIT_FIXED_LEVELS; ++k) {
            ok = tit_put_code(out, channels[c].freq[k], channels[c].prefix[k], TIT_FIXED_SYMBOLS, scratch);
        }
    }
    return ok && tit_put_code(out, left_only, no_bits, 2U, scratch);
}

/* Says that there are copies, by which symbols, and how their lengths become tokens and raw bits. */
static bool put_copy_header(tit_bits *out) {
    static const tit_u32 symbol_field = {.offset = {224U, 512U, 4096U, 8U}, .bits = {0U, 0U, 0U, 15U}};
    static const tit_u32 length_field = {.offset = {3U, 4U, 5U, 9U}, .bits = {0U, 0U, 2U, 8U}};
    static const tit_uint_config lengths = {0};
    if (!tit_bits_reserve(out, 8U)) {
        return false;
    }
    tit_put(out, 1U, 1U);
    tit_put_u32(out, &symbol_field, TIT_FIXED_NUMBER_TOKENS);
    tit_put_u32(out, &length_field, TIT_FIXED_LEAST_COPY);
    return tit_put_uint_config(out, lengths, 8U);
}

bool tit_fixed_put_plan(tit_bits *out, const tit_fixed_channel *channels, uint32_t count) {
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    tit_tree *tree = tit_new(sizeof *tree);
    uint8_t *map = tit_new(TIT_TREE_LEAVES + 1U);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && tree != NULL && map != NULL;
    if (ok) {
        build_tree(tree, count);
        ok = tit_put_tree(out, tree, map, &leaves, scratch) && put_copy_header(out);
    }
    if (ok) {
        map[leaves] = (uint8_t)(count * TIT_FIXED_LEVELS);
        ok = tit_put_context_map(out, map, leaves + 1U, scratch);
    }
    ok = ok && put_codes(out, channels, count, scratch);
    tit_drop(map);
    tit_drop(tree);
    tit_drop(scratch);
    return ok;
}
