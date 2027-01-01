#include "read_pairs_plan.h"

#include "frame.h"

#if TIT_VECTORS

enum {
    GIVEN = 56, /* bits that are put in front of a decoder to see what it makes of them */
    LARGEST_RAW = 12, /* bits of a number of the first channel that a sound file has */
    SLOPES = 3,
    SIGNED_LEVELS = 2 * TIT_PAIR_LEVELS - 1,
    PROPERTIES = TIT_BEFORE + 4,
};

static const tit_uint_config first_config = {.split = 3};
static const tit_uint_config pair_config = {.split = TIT_PAIR_SPLIT_BITS + 1, .msb = TIT_PAIR_RING_BITS, .lsb = 1};

static bool is_config(tit_uint_config a, tit_uint_config b) {
    return a.split == b.split && a.msb == b.msb && a.lsb == b.lsb;
}

static bool is_leaf(const tit_read_node *n, tit_predictor predictor) {
    return n->property == TIT_READ_LEAF && n->predictor == (uint8_t)predictor && n->value == 0 && n->multiplier == 1U;
}

/* Behind the pairs of a palette stand as many places again, whose code has no bits. */
static bool know_palette(const tit_read_tree *tree, tit_pairs_plan *p) {
    const tit_read_node *n = tree->nodes;
    if (tree->count != 5U || n->property != TIT_COLUMN || n->value < TIT_PAIRS || n->value >= TIT_PAIR_MOST_LISTED) {
        return false;
    }
    const tit_read_node *behind = tree->nodes + n->next;
    const tit_read_node *row = behind + 1;
    if (!is_leaf(behind, TIT_PREDICT_ZERO) || p->codes->lone[behind->next] != 0 || row->property != TIT_ROW ||
        row->value != 0 || !is_leaf(tree->nodes + row->next, TIT_PREDICT_LEFT) ||
        !is_leaf(tree->nodes + row->next + 1U, TIT_PREDICT_LEFT)) {
        return false;
    }
    p->listed = (uint32_t)n->value + 1U;
    p->row_codes[0] = tree->nodes[row->next + 1U].next;
    p->row_codes[1] = tree->nodes[row->next].next;
    return true;
}

static uint32_t level_of(uint32_t size, const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    uint32_t level = 0;
    while (level < TIT_PAIR_LEVELS - 1U && size > limits[level]) {
        level += 1U;
    }
    return level;
}

/* Whether a tree asks for nothing else, and no answer changes between two limits. */
static bool are_limits_known(const tit_read_tree *tree, uint32_t properties,
                             const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF || (n->property == TIT_ROW && n->value >= TIT_MAX_GROUP_DIM)) {
            continue;
        }
        bool is_known = false;
        for (uint32_t k = 0; k < TIT_PAIR_LEVELS - 1U; ++k) {
            is_known = is_known || n->value == limits[k] || n->value == -1 - (int32_t)limits[k];
        }
        if (!is_known || n->property >= PROPERTIES || (properties >> (uint32_t)n->property & 1U) == 0U) {
            return false;
        }
    }
    return true;
}

/* A value on a level that has a sign, from the lowest one below 0 up. */
static int32_t value_on(uint32_t level, const uint8_t limits[TIT_PAIR_LEVELS - 1]) {
    const int32_t middle = TIT_PAIR_LEVELS - 1;
    const int32_t at = (int32_t)level - middle;
    return (at > 0) ? limits[at - 1] + 1 : (at < 0) ? -(int32_t)limits[-at - 1] - 1 : 0;
}

/* Notes the code of a level, which has to be the same wherever that comes from. */
static bool note_code(int32_t codes[TIT_PAIR_LEVELS], uint32_t level, const tit_read_node *leaf,
                      tit_predictor predictor) {
    if (!is_leaf(leaf, predictor) || (codes[level] >= 0 && codes[level] != (int32_t)leaf->next)) {
        return false;
    }
    codes[level] = (int32_t)leaf->next;
    return true;
}

/* The code of a number of the first channel follows from the level of the largest slope. */
static bool know_first(const tit_read_tree *tree, int32_t codes[TIT_PAIR_LEVELS]) {
    const uint32_t asked = 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE | 1U << TIT_UPPER_SLOPE;
    int32_t properties[PROPERTIES] = {0};
    bool fits = are_limits_known(tree, asked, tit_pair_slope_limits);
    for (uint32_t i = 0; fits && i < SIGNED_LEVELS * SIGNED_LEVELS * SIGNED_LEVELS; ++i) {
        const int32_t up = value_on(i % SIGNED_LEVELS, tit_pair_slope_limits);
        const int32_t right = value_on(i / SIGNED_LEVELS % SIGNED_LEVELS, tit_pair_slope_limits);
        const int32_t upper = value_on(i / SIGNED_LEVELS / SIGNED_LEVELS, tit_pair_slope_limits);
        properties[TIT_UP_SLOPE] = up;
        properties[TIT_RIGHT_SLOPE] = right;
        properties[TIT_UPPER_SLOPE] = upper;
        const int32_t sizes[SLOPES] = {(up < 0) ? -up : up, (right < 0) ? -right : right, (upper < 0) ? -upper : upper};
        const int32_t beside = (sizes[0] > sizes[1]) ? sizes[0] : sizes[1];
        const uint32_t largest = (uint32_t)((beside > sizes[2]) ? beside : sizes[2]);
        fits = note_code(codes, level_of(largest, tit_pair_slope_limits), tit_tree_walk(tree->nodes, properties),
                         TIT_PREDICT_GRADIENT);
    }
    return fits;
}

/* That of a pair follows from how far the first channel is off its gradient. */
static bool know_pairs(const tit_read_tree *tree, int32_t codes[TIT_PAIR_LEVELS]) {
    int32_t properties[PROPERTIES] = {0};
    bool fits = are_limits_known(tree, 1U << (TIT_BEFORE + 2), tit_pair_error_limits);
    for (uint32_t k = 0; fits && k < TIT_PAIR_LEVELS; ++k) {
        properties[TIT_BEFORE + 2] = value_on(k + TIT_PAIR_LEVELS - 1U, tit_pair_error_limits);
        fits = note_code(codes, k, tit_tree_walk(tree->nodes, properties), TIT_PREDICT_ZERO);
    }
    return fits;
}

/* A token that begins a copy fits as little as one of a number that is too large. */
static uint32_t first_entry(uint32_t token, uint32_t length, bool is_copy) {
    const uint32_t split = 1U << first_config.split;
    const uint32_t raw = (token < split) ? 0U : token - split + first_config.split;
    const bool fits = raw <= LARGEST_RAW && !is_copy;
    const uint32_t base = !fits ? (uint32_t)TIT_ENTRY_NONE : (token < split) ? token : 1U << raw;
    return (length + (fits ? raw : 0U)) | length << TIT_ENTRY_CODE_SHIFT | base << TIT_ENTRY_BASE_SHIFT;
}

/*
 * Of tokens of numbers that are not below 0, which are even, and of that of -1, which stands for a pair of zeros. Any
 * other one is left to the general way.
 */
static uint32_t pair_entry(uint32_t token, uint32_t length, uint32_t listed, bool is_copy) {
    const uint32_t cell = token / 2U;
    const uint32_t others = (listed - TIT_PAIRS) >> TIT_PAIR_OTHER_BITS;
    if (token == 1U && !is_copy) {
        return length | length << TIT_ENTRY_CODE_SHIFT;
    }
    if (is_copy || token % 2U != 0U || cell >= TIT_PAIR_CELLS + others) {
        return length | length << TIT_ENTRY_CODE_SHIFT | TIT_ENTRY_OTHER |
               (uint32_t)TIT_ENTRY_NONE << TIT_ENTRY_BASE_SHIFT;
    }
    if (cell >= TIT_PAIR_CELLS) {
        return (length + TIT_PAIR_OTHER_BITS) | length << TIT_ENTRY_CODE_SHIFT | TIT_ENTRY_OTHER |
               (cell - TIT_PAIR_CELLS) << TIT_PAIR_OTHER_BITS << TIT_ENTRY_BASE_SHIFT;
    }
    const tit_pair_cell c = tit_pair_cell_of(cell);
    return (length + c.bits) | length << TIT_ENTRY_CODE_SHIFT | (uint32_t)c.first_bits << TIT_ENTRY_WIDTH_SHIFT |
           (uint32_t)(uint8_t)c.first << TIT_ENTRY_BASE_SHIFT |
           (uint32_t)(uint8_t)c.second << TIT_ENTRY_BASE_SHIFT << 8U;
}

/* False when a code is longer than a look. */
static bool fill_tables(tit_pairs_plan *p, const int32_t first[TIT_PAIR_LEVELS], const int32_t pairs[TIT_PAIR_LEVELS]) {
    for (uint32_t k = 0; k < TIT_PAIR_LEVELS; ++k) {
        for (uint32_t i = 0; i < 1U << TIT_FIRST_BITS; ++i) {
            tit_in in = {.bits = i, .count = GIVEN};
            const uint32_t token = tit_prefix_token(p->codes, (uint32_t)first[k], &in);
            if (GIVEN - in.count > TIT_FIRST_BITS) {
                return false;
            }
            p->first[k << TIT_FIRST_BITS | i] = first_entry(token, GIVEN - in.count, token >= p->codes->first_length);
        }
        for (uint32_t i = 0; i < 1U << TIT_PAIR_CODE_LOOK; ++i) {
            tit_in in = {.bits = i, .count = GIVEN};
            const uint32_t token = tit_prefix_token(p->codes, (uint32_t)pairs[k], &in);
            if (GIVEN - in.count > TIT_PAIR_CODE_LOOK) {
                return false;
            }
            p->pairs[k << TIT_PAIR_CODE_LOOK | i] =
                pair_entry(token, GIVEN - in.count, p->listed, token >= p->codes->first_length);
        }
    }
    return true;
}

static void fill_order(tit_pairs_plan *p) {
    int16_t rows[2][TIT_PAIRS];
    tit_pair_list(rows[0], rows[1]);
    for (uint32_t k = 0; k < 2U; ++k) {
        int32_t last = (k == 0U) ? 0 : rows[0][0];
        for (uint32_t i = 0; i < TIT_PAIRS; ++i) {
            p->order[k][i] = (uint16_t)tit_pack_signed(rows[k][i] - last);
            last = rows[k][i];
        }
    }
}

titellus_status tit_pairs_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_pairs_plan **plan) {
    const tit_coding *coding = frame->coding;
    const uint32_t known = 1U << TIT_CHANNEL | 1U << TIT_ROW | 1U << TIT_COLUMN | 1U << TIT_UP_SLOPE |
                           1U << TIT_RIGHT_SLOPE | 1U << TIT_UPPER_SLOPE;
    *plan = NULL;
    if (tit_plane_count(&c->kinds) != 3U || !coding->codes.prefix || !coding->codes.copies ||
        coding->tree.asked != known || coding->tree.earlier != 1U) {
        return TITELLUS_OK;
    }
    tit_pairs_plan *p = tit_guard_calloc(c->guard, 1U, sizeof *p);
    tit_read_tree pruned = {.nodes = tit_guard_alloc(c->guard, coding->tree.count, sizeof *pruned.nodes)};
    int32_t first[TIT_PAIR_LEVELS];
    int32_t pairs[TIT_PAIR_LEVELS];
    bool fits = p != NULL && pruned.nodes != NULL && tit_guard_spend(c->guard, 4U * (uint64_t)coding->tree.count);
    memset(first, -1, sizeof first);
    memset(pairs, -1, sizeof pairs);
    if (fits) {
        p->codes = &coding->codes;
        tit_tree_prune(&coding->tree, 0U, 0U, &pruned);
        fits = know_palette(&pruned, p);
    }
    if (fits) {
        tit_tree_prune(&coding->tree, 1U, 0U, &pruned);
        fits = know_first(&pruned, first);
    }
    if (fits) {
        tit_tree_prune(&coding->tree, 2U, 0U, &pruned);
        fits = know_pairs(&pruned, pairs);
    }
    for (uint32_t k = 0; fits && k < TIT_PAIR_LEVELS; ++k) {
        fits = is_config(coding->codes.configs[first[k]], first_config) &&
               is_config(coding->codes.configs[pairs[k]], pair_config);
    }
    fits = fits && fill_tables(p, first, pairs);
    tit_guard_free(c->guard, pruned.nodes);
    if (!fits) {
        tit_pairs_plan_close(c->guard, p);
        return tit_guard_status(c->guard);
    }
    fill_order(p);
    *plan = p;
    return TITELLUS_OK;
}

void tit_pairs_plan_close(tit_guard *guard, tit_pairs_plan *plan) {
    tit_guard_free(guard, plan);
}

/* Repeats numbers from some way back. */
static void copy_numbers(uint16_t *to, uint32_t distance, uint32_t length) {
    for (uint32_t ready = distance; length > 0U; ready *= 2U) {
        const uint32_t count = (length < ready) ? length : ready;
        memcpy(to, to - ready, count * sizeof *to);
        to += count;
        length -= count;
    }
}

/* Reads numbers of a row. width is that of the widest plane, by which the file means some of its distances. */
static bool read_numbers(const tit_codes *codes, uint32_t code, tit_in *in, uint16_t *start, uint32_t first,
                         uint32_t count, uint32_t width) {
    uint16_t *numbers = start + first;
    for (uint32_t i = 0; i < count;) {
        tit_in_fill(in);
        const uint32_t token = tit_prefix_token(codes, code, in);
        if (token < codes->first_length) {
            const uint32_t number = tit_token_value(codes->configs[code], token, in);
            if (number > UINT16_MAX) {
                return false;
            }
            numbers[i] = (uint16_t)number;
            i += 1U;
            continue;
        }
        const uint32_t length = tit_token_value(codes->length_config, token - codes->first_length, in);
        tit_in_fill(in);
        const uint32_t by = tit_prefix_token(codes, codes->distance_code, in);
        const uint32_t distance =
            tit_copy_distance(tit_token_value(codes->configs[codes->distance_code], by, in), width);
        if (length >= count - i || length + codes->min_length > count - i || distance > first + i) {
            return false;
        }
        copy_numbers(numbers + i, distance, length + codes->min_length);
        i += length + codes->min_length;
    }
    return !tit_in_failed(in);
}

/* Goes on from the last pair of the order to those of the group. False when one cannot be a difference. */
static bool list_others(const tit_pairs_plan *plan, const uint16_t *numbers, tit_other_pairs *others) {
    enum { MOST = 1 << 13 };
    const uint16_t *second = numbers + 2U * (size_t)plan->listed;
    int32_t a = TIT_PAIR_SIDE / 2 - 1;
    int32_t b = TIT_PAIR_SIDE / 2 - 1;
    int32_t largest = 0;
    for (uint32_t i = TIT_PAIRS; i < plan->listed; ++i) {
        a += tit_unpack_signed(numbers[i]);
        b += tit_unpack_signed(second[i]);
        others->of[i - TIT_PAIRS] = (uint32_t)(a & UINT16_MAX) | (uint32_t)b << 16U;
        const int32_t size = ((a < 0) ? -a : a) | ((b < 0) ? -b : b);
        largest |= size;
    }
    return largest < MOST;
}

static bool is_front_known(const tit_read_frame *frame, const tit_pairs_plan *plan, const tit_modular *part,
                           uint32_t *colour_type) {
    const tit_transform *t = part->transforms;
    if (!part->shares_coding || part->count != 3U || part->meta != 1U || frame->shared.transform_count != 0U ||
        part->transform_count != 2U || t[0].kind != TIT_TRANSFORM_COLOUR || t[0].first != 0U ||
        t[1].kind != TIT_TRANSFORM_PALETTE || t[1].first != 1U || t[1].planes != 2U || t[1].deltas != plan->listed ||
        t[1].predictor != TIT_PREDICT_GRADIENT || part->planes[0].width != 2U * plan->listed) {
        return false;
    }
    *colour_type = t[0].colour_type;
    return true;
}

bool tit_pairs_open_group(const tit_frame_context *c, const tit_read_frame *frame, const tit_pairs_plan *plan,
                          uint32_t group, uint16_t numbers[4 * TIT_PAIR_MOST_LISTED], uint32_t *colour_type,
                          tit_other_pairs *others, tit_lane_stream *stream) {
    tit_group_stream g;
    const uint32_t width = 2U * plan->listed;
    bool fits = tit_frame_open_group(c, frame, group, &g) == TITELLUS_OK &&
                is_front_known(frame, plan, &g.part, colour_type) && tit_guard_spend(c->guard, width);
    for (uint32_t k = 0; fits && k < 2U; ++k) {
        uint16_t *row = numbers + (size_t)k * width;
        fits = read_numbers(plan->codes, plan->row_codes[k], &g.in, numbers, k * width, plan->listed, width) &&
               memcmp(row, plan->order[k], sizeof plan->order[k]) == 0;
    }
    fits = fits && list_others(plan, numbers, others) && tit_lane_stream_from(&g.in, 0U, g.start, g.size, stream);
    tit_modular_close(c->guard, &g.part);
    return fits;
}

#endif
