#include "photo_plan.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"

/* The tree of a plan has to say the same as the plan does for every cell, however small it has to be. */
enum {
    BEFORE_ERROR = TIT_BEFORE + 2, /* the gradient's error in the channel before */
    DEEPEST = 64, /* questions, that the level of plain files allows */
};

typedef struct surroundings {
    int32_t channel;
    int32_t error;
    int32_t before;
    int32_t slopes[4]; /* left, up, right and upper; the last two are only asked for where nothing is weighed */
    bool is_light;
} surroundings;

static int32_t property_of(const surroundings *s, tit_property property) {
    switch ((uint32_t)property) {
    case TIT_CHANNEL:
        return s->channel;
    case TIT_WEIGHTED_ERROR:
    case TIT_LEFT_LESS_GUESS:
        CHECK(s->is_light == (property == TIT_LEFT_LESS_GUESS));
        return s->error;
    case BEFORE_ERROR:
        return s->before;
    case TIT_LEFT_SLOPE:
        return s->slopes[0];
    case TIT_UP_SLOPE:
        return s->slopes[1];
    case TIT_RIGHT_SLOPE:
    case TIT_UPPER_SLOPE:
        CHECK(s->is_light);
        return s->slopes[(property == TIT_RIGHT_SLOPE) ? 2 : 3];
    default:
        CHECK(false);
        return 0;
    }
}

static uint32_t count_leaves(const tit_tree *tree, uint32_t node) {
    const tit_node *n = &tree->nodes[node];
    return (n->property == TIT_LEAF)
               ? 1U
               : count_leaves(tree, n->data.question.above) + count_leaves(tree, n->data.question.below);
}

static void check_leaf(const tit_photo_plan *plan, const surroundings *s, const tit_cell_plan *cell) {
    const tit_node *n = plan->tree.nodes;
    uint32_t depth = 0;
    while (n->property != TIT_LEAF) {
        depth += 1U;
        const bool above = property_of(s, n->property) > n->data.question.threshold;
        n = plan->tree.nodes + (above ? n->data.question.above : n->data.question.below);
    }
    const tit_predictor other = s->is_light ? TIT_PREDICT_MEAN : TIT_PREDICT_WEIGHTED;
    const tit_predictor guess = (cell->guess == TIT_GUESS_WEIGHTED) ? other : TIT_PREDICT_GRADIENT;
    CHECK(depth <= DEEPEST);
    CHECK(n->data.leaf.code == cell->code && n->data.leaf.predictor == guess && n->data.leaf.offset == 0);
}

/* The smallest size that lies in a level; the largest one is just below the next level. */
static int32_t least_size(const int16_t *limits, uint32_t level) {
    return (level == 0U) ? 0 : limits[level - 1U] + 1;
}

/* Every cell with the least size of its levels, with both signs and each slope as the largest one. */
static void check_channel(const tit_photo_plan *plan, const tit_plan_limits *limits, uint32_t c) {
    const bool is_light = limits->is_light[c];
    const uint32_t slope_levels = tit_slope_levels(is_light);
    const uint32_t errors = is_light ? TIT_MISS_LEVELS : TIT_ERROR_LEVELS;
    const uint32_t cells = errors * TIT_BEFORE_LEVELS * slope_levels;
    uint16_t box_of[TIT_CHANNEL_CELLS];
    tit_grid_list_boxes(tit_grid_of(limits, c), box_of);
    for (uint32_t cell = 0; cell < cells; ++cell) {
        const uint32_t before = cell / slope_levels % TIT_BEFORE_LEVELS;
        if (!tit_has_before(c) && before != 0U) {
            continue;
        }
        const int32_t error =
            least_size(is_light ? tit_miss_limits : tit_error_limits, cell / (slope_levels * TIT_BEFORE_LEVELS));
        const int32_t slope = least_size(is_light ? tit_steep_limits : tit_slope_limits, cell % slope_levels);
        for (uint32_t way = 0; way < (is_light ? 16U : 8U); ++way) {
            surroundings s = {
                .channel = (int32_t)c,
                .error = (way & 1U) != 0U ? -error : error,
                .before = least_size(tit_before_limits, before),
                .is_light = is_light,
            };
            s.slopes[way >> 2U] = (way & 2U) != 0U ? -slope : slope;
            check_leaf(plan, &s, &plan->boxes[c * limits->boxes + box_of[cell]]);
        }
    }
}

/*
 * Counts that are so different from box to box that every cut pays, and what a tree of so many leaves makes of them.
 * lights has a bit for each channel in which nothing is weighed.
 */
static uint32_t check_plan(uint64_t pixels, uint32_t lights, uint32_t max_leaves) {
    tit_plan_limits limits = {
        .grids = {tit_photo_choose_grid(pixels, false), tit_photo_choose_grid(pixels, true)},
        .channels = TIT_PHOTO_CHANNELS,
        .most_codes = TIT_PHOTO_MAX_CODES,
        .share = 1.0F,
        .max_leaves = max_leaves,
        .plain = true,
    };
    limits.boxes = tit_grid_boxes(limits.grids[0]);
    CHECK(tit_grid_boxes(limits.grids[1]) <= limits.boxes);
    for (uint32_t c = 0; c < limits.channels; ++c) {
        limits.is_light[c] = (lights >> c & 1U) != 0U;
    }
    const uint32_t boxes = limits.boxes;
    tit_box_counts *counts = calloc((size_t)boxes * limits.channels, sizeof *counts);
    tit_photo_plan *plan = malloc(sizeof *plan);
    CHECK(counts != NULL && plan != NULL);
    for (uint32_t box = 0; box < boxes * limits.channels; ++box) {
        for (uint32_t guess = 0; guess < TIT_GUESSES; ++guess) {
            counts[box].of[guess][(box * 7U + guess * (box % 3U)) % 24U] = 5000U;
            counts[box].of[guess][(box * 11U + 5U) % 24U] += 900U;
        }
    }
    tit_channel_cuts cuts[TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < limits.channels; ++c) {
        tit_photo_cut_channel(&cuts[c], counts + c * boxes, c, &limits);
    }
    CHECK(tit_photo_make_plan(plan, counts, cuts, &limits));
    const uint32_t leaves = count_leaves(&plan->tree, 0U);
    CHECK(leaves <= max_leaves);
    for (uint32_t c = 0; c < limits.channels; ++c) {
        check_channel(plan, &limits, c);
    }
    free(plan);
    free(counts);
    return leaves;
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    static const uint64_t sizes[] = {1U << 12U, 1U << 16U, 1U << 20U}; /* one for each grid */
    for (uint32_t i = 0; i < 4U * (sizeof sizes / sizeof *sizes); i += step) {
        static const uint32_t lights[4] = {0U, 15U, 2U, 5U};
        const uint64_t pixels = sizes[i / 4U];
        const uint32_t most = check_plan(pixels, lights[i % 4U], TIT_TREE_LEAVES);
        CHECK(most > 32U);
        for (uint32_t limit = most - 1U; limit >= 4U; limit /= 2U) {
            (void)check_plan(pixels, lights[i % 4U], limit);
        }
    }
    return 0;
}
