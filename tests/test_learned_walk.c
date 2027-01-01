#include "learned_walk.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"

/*
 * The leaves and numbers that a walk finds have to be those that the format's rules give when each question is asked.
 */
enum { ROUNDS = 400, WIDEST = 90, HIGHEST = 12, PLANES = 2, BY_LEAF = 3 };

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13U;
    *state ^= *state >> 17U;
    *state ^= *state << 5U;
    return *state;
}

/* A sample, or what the format puts in its place outside of the plane. */
static int32_t sample_at(const tit_learned_plane *p, int32_t x, int32_t y) {
    return p->samples[(size_t)y * p->width + (size_t)x];
}

typedef struct nearby {
    int32_t left;
    int32_t up;
    int32_t up_left;
    int32_t up_right;
    int32_t up_up;
    int32_t left_left;
} nearby;

static nearby look(const tit_learned_plane *p, int32_t x, int32_t y) {
    nearby n;
    n.left = (x > 0) ? sample_at(p, x - 1, y) : (y > 0) ? sample_at(p, x, y - 1) : 0;
    n.up = (y > 0) ? sample_at(p, x, y - 1) : n.left;
    n.up_left = (x > 0 && y > 0) ? sample_at(p, x - 1, y - 1) : n.left;
    n.up_right = (x + 1 < (int32_t)p->width && y > 0) ? sample_at(p, x + 1, y - 1) : n.up;
    n.up_up = (y > 1) ? sample_at(p, x, y - 2) : n.up;
    n.left_left = (x > 1) ? sample_at(p, x - 2, y) : n.left;
    return n;
}

static int32_t middle_gradient(const nearby *n) {
    const int32_t low = (n->left < n->up) ? n->left : n->up;
    const int32_t high = (n->left < n->up) ? n->up : n->left;
    const int32_t gradient = n->left + n->up - n->up_left;
    return (gradient < low) ? low : (gradient > high) ? high : gradient;
}

static int32_t value_of(const tit_learned_plane *p, uint32_t property, int32_t x, int32_t y) {
    const nearby n = look(p, x, y);
    if (property >= TIT_BEFORE) {
        if (!p->has_before) {
            return 0;
        }
        const nearby before = look(p - 1, x, y);
        const int32_t value = sample_at(p - 1, x, y);
        const int32_t error = value - middle_gradient(&before);
        const int32_t values[4] = {abs(value), value, abs(error), error};
        return values[property - TIT_BEFORE];
    }
    const nearby left = (x > 0) ? look(p, x - 1, y) : (nearby){0};
    const int32_t values[TIT_WEIGHTED_ERROR] = {
        [TIT_CHANNEL] = (int32_t)p->channel,
        [TIT_ROW] = y,
        [TIT_COLUMN] = x,
        [TIT_UP_SIZE] = abs(n.up),
        [TIT_LEFT_SIZE] = abs(n.left),
        [TIT_UP] = n.up,
        [TIT_LEFT] = n.left,
        [TIT_LEFT_LESS_GUESS] = n.left - ((x > 0) ? left.left + left.up - left.up_left : 0),
        [TIT_GRADIENT] = n.left + n.up - n.up_left,
        [TIT_LEFT_SLOPE] = n.left - n.up_left,
        [TIT_UP_SLOPE] = n.up_left - n.up,
        [TIT_RIGHT_SLOPE] = n.up - n.up_right,
        [TIT_UPPER_SLOPE] = n.up - n.up_up,
        [TIT_OUTER_SLOPE] = n.left - n.left_left,
    };
    return values[property];
}

static int32_t guess_of(const nearby *n, tit_predictor predictor) {
    const int32_t mean = (n->left + n->up) / 2;
    const int32_t select = (abs(n->up - n->up_left) < abs(n->left - n->up_left)) ? n->left : n->up;
    const int32_t guesses[] = {0, n->left, n->up, mean, select, middle_gradient(n)};
    return guesses[predictor];
}

/* Grows a tree in any shape below a node, and numbers its leaves by their codes. Thresholds are values of the plane. */
static uint32_t grow(tit_tree *tree, const tit_learned_plane *p, uint32_t leaves, uint32_t *named, uint32_t *random) {
    if (leaves == 1U) {
        const int32_t offset = ((next_random(random) & 3U) == 0U) ? (int32_t)(next_random(random) % 41U) - 20 : 0;
        const uint32_t leaf = tit_add_leaf(tree, (tit_predictor)(next_random(random) % 6U), offset, 0U);
        tree->nodes[leaf].data.leaf.code = (uint8_t)*named;
        *named += 1U;
        return leaf;
    }
    uint32_t property = next_random(random) % TIT_LEARNED_PROPERTIES;
    property = (property == TIT_STREAM || property == TIT_WEIGHTED_ERROR) ? (uint32_t)TIT_GRADIENT : property;
    const int32_t x = (int32_t)(next_random(random) % p->width);
    const int32_t y = (int32_t)(next_random(random) % p->height);
    const uint32_t node = tit_add_question(tree, (tit_property)property, value_of(p, property, x, y));
    const uint32_t lower = 1U + next_random(random) % (leaves - 1U);
    const uint32_t below = grow(tree, p, lower, named, random);
    const uint32_t above = grow(tree, p, leaves - lower, named, random);
    tree->nodes[node].data.question.below = (uint16_t)below;
    tree->nodes[node].data.question.above = (uint16_t)above;
    return node;
}

static void check_plane(const tit_tree *tree, const tit_learned_plane *p) {
    static uint8_t leaves[WIDEST * HIGHEST];
    static uint16_t numbers[WIDEST * HIGHEST];
    for (uint32_t plain = 0; plain < 2U; ++plain) {
        tit_learned_walk *walk = tit_learned_open_walk(tree, 0U, WIDEST, plain != 0U);
        CHECK(walk != NULL);
        tit_learned_walk_plane(walk, p, leaves, numbers);
        tit_learned_close_walk(walk);
        for (uint32_t i = 0; i < p->width * p->height; ++i) {
            const int32_t x = (int32_t)(i % p->width);
            const int32_t y = (int32_t)(i / p->width);
            const tit_node *n = tree->nodes;
            while (n->property != TIT_LEAF) {
                const bool above = value_of(p, n->property, x, y) > n->data.question.threshold;
                n = tree->nodes + (above ? n->data.question.above : n->data.question.below);
            }
            const nearby around = look(p, x, y);
            const int32_t left = sample_at(p, x, y) - guess_of(&around, n->data.leaf.predictor) - n->data.leaf.offset;
            CHECK(leaves[i] == n->data.leaf.code);
            CHECK(numbers[i] == ((left < 0) ? -2 * left - 1 : 2 * left));
        }
    }
}

int main(void) {
    static int16_t samples[PLANES][WIDEST * HIGHEST];
    tit_tree *tree = malloc(sizeof *tree);
    uint32_t random = 77U;
    CHECK(tree != NULL);
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        const uint32_t width = 1U + next_random(&random) % WIDEST;
        const uint32_t height = 1U + next_random(&random) % HIGHEST;
        const int32_t range = 2 << (next_random(&random) % 10U);
        for (uint32_t i = 0; i < PLANES * width * height; ++i) {
            samples[i / (width * height)][i % (width * height)] =
                (int16_t)((int32_t)(next_random(&random) % (uint32_t)(2 * range)) - range);
        }
        tit_learned_plane planes[PLANES];
        for (uint32_t c = 0; c < PLANES; ++c) {
            planes[c] = (tit_learned_plane){
                .samples = samples[c], .width = width, .height = height, .channel = c, .has_before = c > 0U};
        }
        const uint32_t leaves = (round % 4U == 0U) ? 1U + round % BY_LEAF : 1U + next_random(&random) % 250U;
        const uint32_t which = round % PLANES;
        uint32_t named = 0;
        tree->count = 0;
        (void)grow(tree, &planes[which], leaves, &named, &random);
        check_plane(tree, &planes[which]);
    }
    free(tree);
    return 0;
}
