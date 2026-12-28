#include "photo_plan.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"

/* The tree of a plan has to say the same as the plan does for every cell, however small it has to be. */
enum {
    BEFORE_ERROR = TIT_BEFORE + 2, /* the gradient's error in the channel before */
};

typedef struct surroundings {
    int32_t channel;
    int32_t error;
    int32_t before;
    int32_t up_slope;
    int32_t left_slope;
} surroundings;

static int32_t property_of(const surroundings *s, tit_property property) {
    switch ((uint32_t)property) {
    case TIT_CHANNEL:
        return s->channel;
    case TIT_WEIGHTED_ERROR:
        return s->error;
    case BEFORE_ERROR:
        return s->before;
    case TIT_UP_SLOPE:
        return s->up_slope;
    case TIT_LEFT_SLOPE:
        return s->left_slope;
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
    while (n->property != TIT_LEAF) {
        const bool above = property_of(s, n->property) > n->data.question.threshold;
        n = plan->tree.nodes + (above ? n->data.question.above : n->data.question.below);
    }
    const tit_predictor guess = (cell->guess == TIT_GUESS_WEIGHTED) ? TIT_PREDICT_WEIGHTED : TIT_PREDICT_GRADIENT;
    CHECK(n->data.leaf.code == cell->code && n->data.leaf.predictor == guess && n->data.leaf.offset == 0);
}

/* The smallest size that lies in a level; the largest one is just below the next level. */
static int32_t least_size(const int16_t *limits, uint32_t level) {
    return (level == 0U) ? 0 : limits[level - 1U] + 1;
}

/* Every cell with the least size of its levels, with both signs and either slope as the larger one. */
static void check_tree(const tit_photo_plan *plan, const tit_plan_limits *limits) {
    uint16_t box_of[TIT_CHANNEL_CELLS];
    tit_grid_list_boxes(limits->grid, box_of);
    for (uint32_t c = 0; c < limits->channels; ++c) {
        for (uint32_t cell = 0; cell < TIT_CHANNEL_CELLS; ++cell) {
            const uint32_t before = cell / TIT_SLOPE_LEVELS % TIT_BEFORE_LEVELS;
            if (!tit_has_before(c) && before != 0U) {
                continue;
            }
            const int32_t error = least_size(tit_error_limits, cell / (TIT_SLOPE_LEVELS * TIT_BEFORE_LEVELS));
            const int32_t slope = least_size(tit_slope_limits, cell % TIT_SLOPE_LEVELS);
            for (uint32_t way = 0; way < 8U; ++way) {
                const int32_t signed_slope = (way & 2U) != 0U ? -slope : slope;
                const surroundings s = {
                    .channel = (int32_t)c,
                    .error = (way & 1U) != 0U ? -error : error,
                    .before = least_size(tit_before_limits, before),
                    .up_slope = (way & 4U) != 0U ? signed_slope : 0,
                    .left_slope = (way & 4U) != 0U ? 0 : signed_slope,
                };
                check_leaf(plan, &s, &plan->boxes[c * tit_grid_boxes(limits->grid) + box_of[cell]]);
            }
        }
    }
}

/* Counts that are so different from box to box that every cut pays, and what a tree of so many leaves makes of them. */
static uint32_t check_plan(uint64_t pixels, uint32_t max_leaves) {
    const tit_plan_limits limits = {
        .grid = tit_photo_choose_grid(pixels),
        .channels = TIT_PHOTO_CHANNELS,
        .most_codes = TIT_PHOTO_MAX_CODES,
        .share = 1.0F,
        .max_leaves = max_leaves,
        .plain = true,
    };
    const uint32_t boxes = tit_grid_boxes(limits.grid);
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
    check_tree(plan, &limits);
    free(plan);
    free(counts);
    return leaves;
}

int main(void) {
    static const uint64_t sizes[] = {1U << 12U, 1U << 16U, 1U << 20U}; /* one for each grid */
    for (uint32_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        const uint32_t most = check_plan(sizes[i], TIT_TREE_LEAVES);
        CHECK(most > 64U);
        for (uint32_t limit = most - 1U; limit >= 4U; limit /= 2U) {
            (void)check_plan(sizes[i], limit);
        }
    }
    return 0;
}
