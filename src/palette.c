#include "palette.h"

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

static int32_t clamped_gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    const int32_t v = left + up - up_left;
    return (v < low) ? low : (v > high) ? high : v;
}

bool tit_push_palette(tit_symbols *s, const int32_t *palette, uint32_t colours, uint32_t channels) {
    if (!tit_symbols_reserve(s, (size_t)colours * channels)) {
        return false;
    }
    for (uint32_t c = 0; c < channels; ++c) {
        const int32_t *row = palette + (size_t)c * colours;
        const int32_t *above = (c > 0U) ? row - colours : NULL;
        for (uint32_t i = 0; i < colours; ++i) {
            int32_t guess = 0;
            if (c == 0U) {
                guess = (i > 0U) ? row[i - 1U] : 0;
            } else {
                guess = (i > 0U) ? clamped_gradient(row[i - 1U], above[i], above[i - 1U]) : above[0];
            }
            const uint32_t same = (c > 0U && (i == 0U || above[i - 1U] == above[i])) ? 1U : 0U;
            const uint32_t context = 2U * ((c < 2U) ? c : 2U) + same;
            tit_push(s, context, tit_indexed_config, tit_pack_signed(row[i] - guess));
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
