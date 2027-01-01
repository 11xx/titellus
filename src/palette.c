#include "palette.h"

#include "cpu.h"
#include "numbers.h"

/* In a row of the palette, whether the channel before stays the same from the last colour to this one matters. */
static uint16_t row_leaves(tit_tree *tree, uint32_t row) {
    const uint8_t context = (uint8_t)(2U * row);
    const tit_predictor predictor = (row == 0U) ? TIT_PREDICT_LEFT : TIT_PREDICT_GRADIENT;
    if (row == 0U) {
        return (uint16_t)tit_add_leaf(tree, predictor, 0, context);
    }
    const uint32_t more = tit_add_question(tree, TIT_UP_SLOPE, 0);
    const uint32_t less = tit_add_question(tree, TIT_UP_SLOPE, -1);
    const uint16_t changed = (uint16_t)tit_add_leaf(tree, predictor, 0, context);
    tree->nodes[more].data.question.above = changed;
    tree->nodes[more].data.question.below = (uint16_t)less;
    tree->nodes[less].data.question.above = (uint16_t)tit_add_leaf(tree, predictor, 0, context + 1U);
    tree->nodes[less].data.question.below = changed;
    return (uint16_t)more;
}

uint16_t tit_add_palette_leaves(tit_tree *tree) {
    const uint32_t last = tit_add_question(tree, TIT_ROW, 1);
    const uint32_t second = tit_add_question(tree, TIT_ROW, 0);
    tree->nodes[last].data.question.above = row_leaves(tree, 2U);
    tree->nodes[last].data.question.below = (uint16_t)second;
    tree->nodes[second].data.question.above = row_leaves(tree, 1U);
    tree->nodes[second].data.question.below = row_leaves(tree, 0U);
    return (uint16_t)last;
}

/*
 * The numbers and ways of some colours in a channel, which is the change from the left, or from the gradient where there
 * is a channel above. Each of the rows has a colour in front. Returns all bits that any number has. There are no
 * branches, so that compilers can make vector code of it.
 */
static inline __attribute__((always_inline)) uint32_t find_changes(const int32_t *restrict row,
                                                                   const int32_t *restrict above, uint32_t context,
                                                                   uint32_t count, uint16_t *restrict numbers,
                                                                   uint16_t *restrict ways) {
    uint32_t all = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t left = row[i];
        const int32_t up = (above != NULL) ? above[i + 1U] : left;
        const int32_t up_left = (above != NULL) ? above[i] : left;
        const int32_t low = (left < up) ? left : up;
        const int32_t high = (left < up) ? up : left;
        const int32_t sum = left + up - up_left;
        const int32_t above_low = (sum < low) ? low : sum;
        const uint32_t number = tit_pack_signed(row[i + 1U] - ((above_low > high) ? high : above_low));
        const uint32_t same = (above != NULL && up == up_left) ? 1U : 0U;
        all |= number;
        numbers[i] = (uint16_t)number;
        ways[i] = (uint16_t)((context + same) << TIT_WAY_BITS);
    }
    return all;
}

#if TIT_X86
TIT_AVX2 static uint32_t find_changes_avx2(const int32_t *row, const int32_t *above, uint32_t context, uint32_t count,
                                           uint16_t *numbers, uint16_t *ways) {
    return (above != NULL) ? find_changes(row, above, context, count, numbers, ways)
                           : find_changes(row, NULL, context, count, numbers, ways);
}
#endif

/* Pushes the symbols of some colours, which have to be numbers of 16 bits. False when one is not. */
static bool push_some(tit_symbols *s, const int32_t *row, const int32_t *above, uint32_t context, uint32_t count) {
    uint16_t numbers[TIT_MOST_IN_ROW];
    uint16_t ways[TIT_MOST_IN_ROW];
    uint32_t all;
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        all = find_changes_avx2(row, above, context, count, numbers, ways);
    } else {
        all = find_changes(row, above, context, count, numbers, ways);
    }
#else
    all = find_changes(row, above, context, count, numbers, ways);
#endif
    if (all > UINT16_MAX) {
        return false;
    }
    tit_make_symbols(numbers, ways, count, s->items + s->count);
    tit_count_symbols(s->counts, s->items + s->count, count);
    s->count += count;
    return true;
}

static void push_one(tit_symbols *s, const int32_t *row, const int32_t *above, uint32_t context) {
    uint16_t number;
    uint16_t way;
    const uint32_t all = find_changes(row, above, context, 1U, &number, &way);
    tit_push(s, way >> TIT_WAY_BITS, tit_indexed_config, all);
}

bool tit_push_palette(tit_symbols *s, const int32_t *palette, uint32_t colours, uint32_t channels) {
    if (!tit_symbols_reserve(s, (size_t)colours * channels)) {
        return false;
    }
    for (uint32_t c = 0; c < channels && colours > 0U; ++c) {
        const int32_t *row = palette + (size_t)c * colours;
        const int32_t *above = (c > 0U) ? row - colours : NULL;
        const uint32_t context = 2U * ((c < 2U) ? c : 2U);
        const int32_t guess = (c > 0U) ? above[0] : 0;
        tit_push(s, context + ((c > 0U) ? 1U : 0U), tit_indexed_config, tit_pack_signed(row[0] - guess));
        for (uint32_t i = 1; i < colours;) {
            const uint32_t count = (colours - i < TIT_MOST_IN_ROW) ? colours - i : TIT_MOST_IN_ROW;
            const int32_t *from = row + i - 1U;
            const int32_t *from_above = (above != NULL) ? above + i - 1U : NULL;
            const bool fits = push_some(s, from, from_above, context, count);
            for (uint32_t k = 0; !fits && k < count; ++k) {
                push_one(s, from + k, (above != NULL) ? from_above + k : NULL, context);
            }
            i += count;
        }
    }
    return true;
}

/* The first column of each context but the first one. Behind them the places come closer to each other. */
static const uint32_t place_columns[TIT_PLACE_CONTEXTS - 1] = {16U, 128U, 1024U};

uint16_t tit_add_place_leaves(tit_tree *tree, uint32_t context) {
    uint16_t below = (uint16_t)tit_add_leaf(tree, TIT_PREDICT_LEFT, 0, (uint8_t)context);
    for (uint32_t i = 0; i < TIT_PLACE_CONTEXTS - 1U; ++i) {
        const uint32_t question = tit_add_question(tree, TIT_COLUMN, (int32_t)place_columns[i] - 1);
        tree->nodes[question].data.question.above =
            (uint16_t)tit_add_leaf(tree, TIT_PREDICT_LEFT, 0, (uint8_t)(context + i + 1U));
        tree->nodes[question].data.question.below = below;
        below = (uint16_t)question;
    }
    return below;
}

bool tit_push_places(tit_symbols *s, const uint32_t *places, uint32_t count, uint32_t context) {
    if (!tit_symbols_reserve(s, count)) {
        return false;
    }
    uint32_t last = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t step = 0;
        while (step < TIT_PLACE_CONTEXTS - 1U && i >= place_columns[step]) {
            step += 1U;
        }
        tit_push(s, context + step, tit_indexed_config, tit_pack_signed((int32_t)places[i] - (int32_t)last));
        last = places[i];
    }
    return true;
}

void tit_put_palette_header(tit_bits *out, uint32_t colours, uint32_t channels) {
    static const tit_u32 colours_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    tit_put(out, 1U | 1U << 1U | 1U << 2U, 4U); /* the shared tree, default weights, one transform */
    tit_put(out, 1U, 2U); /* a palette */
    tit_put(out, 0U, 5U); /* from the first channel */
    static const tit_u32 channels_field = {.offset = {1U, 3U, 4U, 1U}, .bits = {0U, 0U, 0U, 13U}};
    tit_put_u32(out, &channels_field, channels);
    tit_put_u32(out, &colours_field, colours);
    tit_put(out, 0U, 6U); /* no differences, no prediction */
}
