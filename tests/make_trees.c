#include "make_trees.h"

#include "check.h"

enum {
    MOST_IDEAS = 24,
    DEEPEST = 5,
    NO_LEAF = MAKE_NODES,
    FIRST_GROUP_STREAM = 21,
    PHOTO_QUESTIONS = 4,
    RIGHT_LIMITS = 2, /* as many as vectors know */
};

/*
 * A tree as a writer thinks of it: a question asks how far a property, or the larger of two, is from the middle. In the
 * file, each of these takes two or more nodes, and parts of the tree stand there more than once.
 */
typedef struct idea {
    int16_t property; /* or TIT_READ_LEAF */
    int16_t second; /* or TIT_READ_LEAF */
    bool has_four; /* the slopes to the right and above come behind the second property */
    bool is_one_sided; /* only what is larger than the limit is far */
    int32_t middle;
    int32_t limit;
    uint32_t far; /* the idea to go on with */
    uint32_t near;
    uint32_t leaf;
    int32_t offset;
    uint8_t predictor;
} idea;

typedef struct idea_tree {
    idea items[MOST_IDEAS];
    uint32_t count;
    uint32_t leaves;
    uint32_t photo_question; /* that a photograph's tree asks again and again, or PHOTO_QUESTIONS */
    bool is_light; /* a photograph's tree without the weighted guess */
    int32_t right_limits[RIGHT_LIMITS]; /* of slopes to the right */
} idea_tree;

/* What stands at a node that waits for its place: an idea, and how much of its question has been asked. */
typedef struct waiting_node {
    uint32_t idea;
    uint32_t step;
} waiting_node;

static idea pick_leaf(maker *m, make_tree_style style, uint8_t only, uint32_t number) {
    static const uint8_t predictors[4] = {TIT_PREDICT_ZERO, TIT_PREDICT_LEFT, TIT_PREDICT_UP, TIT_PREDICT_GRADIENT};
    idea leaf = {.property = TIT_READ_LEAF, .leaf = number};
    if (style == MAKE_TREE_LEVELS) {
        leaf.predictor = TIT_PREDICT_GRADIENT;
    } else if (style == MAKE_TREE_SLOPES || style == MAKE_TREE_STEEPEST) {
        leaf.predictor = (style == MAKE_TREE_SLOPES && make_chance(m, 2U)) ? TIT_PREDICT_GRADIENT : TIT_PREDICT_WIDE;
    } else if (style == MAKE_TREE_PHOTO) {
        leaf.predictor = make_chance(m, 3U) ? TIT_PREDICT_GRADIENT : TIT_PREDICT_WEIGHTED;
    } else {
        leaf.predictor = (only < TIT_PREDICTORS) ? only : predictors[make_pick(m, 4U)];
        leaf.offset = (only < TIT_PREDICTORS || make_chance(m, 2U))
                          ? 0
                          : (int32_t)make_pick(m, make_chance(m, 10U) ? 14000U : 40U);
    }
    return leaf;
}

static idea pick_level(maker *m) {
    const bool is_inner = make_chance(m, 2U);
    if (make_chance(m, 6U)) {
        return (idea){
            .property = TIT_CHANNEL, .second = TIT_READ_LEAF, .is_one_sided = true, .limit = (int32_t)make_pick(m, 3U)};
    }
    return (idea){.property = is_inner ? TIT_LEFT_SLOPE : TIT_RIGHT_SLOPE,
                  .second = is_inner ? TIT_UP_SLOPE : TIT_OUTER_SLOPE,
                  .limit = (int32_t)make_pick(m, make_chance(m, 40U) ? 60U : 15U)};
}

/* The larger of two slopes, or the one to the right. */
static idea pick_slope(maker *m, const idea_tree *t) {
    static const int32_t odd[5] = {INT32_MAX, INT32_MAX - 1, 1 << 21, (1 << 21) - 1, 1 << 20};
    if (make_chance(m, 6U)) {
        return (idea){
            .property = TIT_CHANNEL, .second = TIT_READ_LEAF, .is_one_sided = true, .limit = (int32_t)make_pick(m, 3U)};
    }
    idea q = {.property = TIT_LEFT_SLOPE, .second = TIT_UP_SLOPE, .limit = (int32_t)make_pick(m, 40U)};
    if (make_chance(m, 3U)) {
        q = (idea){
            .property = TIT_RIGHT_SLOPE, .second = TIT_READ_LEAF, .limit = t->right_limits[make_pick(m, RIGHT_LIMITS)]};
    }
    q.limit = make_chance(m, 30U) ? odd[make_pick(m, 5U)] : q.limit;
    return q;
}

static idea pick_question(maker *m, make_tree_style style, const idea_tree *t) {
    static const int16_t alike[8] = {TIT_LEFT_SLOPE, TIT_UP_SLOPE, TIT_RIGHT_SLOPE, TIT_LEFT,
                                     TIT_LEFT,       TIT_LEFT,     TIT_UP,          TIT_ROW};
    idea q = {.second = TIT_READ_LEAF};
    if (style == MAKE_TREE_LEVELS) {
        return pick_level(m);
    }
    if (style == MAKE_TREE_SLOPES || style == MAKE_TREE_STEEPEST) {
        return pick_slope(m, t);
    }
    if (style == MAKE_TREE_NUMBERS && make_chance(m, 6U)) { /* the groups of small frames begin with this stream */
        return (idea){.property = TIT_STREAM,
                      .second = TIT_READ_LEAF,
                      .is_one_sided = true,
                      .limit = FIRST_GROUP_STREAM + (int32_t)make_pick(m, 8U)};
    }
    if (style == MAKE_TREE_NUMBERS) {
        q.property = alike[make_pick(m, 8U)];
        const bool is_sample = q.property == TIT_LEFT || q.property == TIT_UP;
        q.is_one_sided = q.property == TIT_ROW || (is_sample && make_chance(m, 2U));
        if (is_sample && q.is_one_sided) {
            q.limit = (int32_t)(1U << make_pick(m, 8U)) - 1;
        } else {
            q.limit = q.is_one_sided ? (int32_t)make_pick(m, 60U) : 0;
            q.middle = is_sample ? (int32_t)make_pick(m, 3U) * 7 : 0;
        }
        return q;
    }
    q.limit = (int32_t)make_pick(m, make_chance(m, 2U) ? 6U : 90U);
    switch ((t->photo_question < PHOTO_QUESTIONS) ? t->photo_question : make_pick(m, PHOTO_QUESTIONS)) {
    case 0:
        q.property = TIT_CHANNEL;
        q.is_one_sided = true;
        q.limit = (int32_t)make_pick(m, 3U);
        break;
    case 1:
        q.property = TIT_BEFORE + 2;
        q.is_one_sided = true;
        break;
    case 2:
        q.property = TIT_LEFT_SLOPE;
        q.second = TIT_UP_SLOPE;
        q.has_four = t->is_light && !make_chance(m, 30U); /* to ask for two of four is more than lanes can do */
        break;
    default:
        q.property = t->is_light ? TIT_LEFT_LESS_GUESS : TIT_WEIGHTED_ERROR;
        q.limit = make_chance(m, 8U) ? 70000 : q.limit * (t->is_light ? 1 : 3);
        break;
    }
    return q;
}

/* Questions about the column alone, as large palettes have them. */
static uint32_t add_columns(maker *m, idea_tree *t, uint32_t depth) {
    const uint32_t at = t->count++;
    if (depth == DEEPEST || make_chance(m, 4U)) {
        t->items[at] = (idea){.property = TIT_READ_LEAF, .leaf = t->leaves++, .predictor = TIT_PREDICT_LEFT};
        return at;
    }
    idea q = {.property = TIT_COLUMN, .second = TIT_READ_LEAF, .is_one_sided = true};
    q.limit = (int32_t)(make_chance(m, 2U) ? (1U << make_pick(m, 11U)) - 1U : make_pick(m, 700U));
    q.near = t->count++;
    t->items[q.near] = (idea){.property = TIT_READ_LEAF, .leaf = t->leaves++, .predictor = TIT_PREDICT_LEFT};
    q.far = add_columns(m, t, depth + 1U);
    t->items[at] = q;
    return at;
}

static uint32_t add_idea(maker *m, idea_tree *t, make_tree_style style, uint8_t only, uint32_t depth) {
    const uint32_t at = t->count++;
    const bool asks_one = style == MAKE_TREE_PHOTO && t->photo_question < PHOTO_QUESTIONS;
    if (depth == 0U && style == MAKE_TREE_STEEPEST) {
        idea q = {.property = TIT_LEFT_SLOPE, .second = TIT_UP_SLOPE, .limit = INT32_MAX};
        q.far = add_idea(m, t, style, only, DEEPEST);
        q.near = add_idea(m, t, style, only, 1U);
        t->items[at] = q;
        return at;
    }
    if (depth == DEEPEST || t->count + 2U > MOST_IDEAS - depth || make_chance(m, asks_one ? 12U : 4U)) {
        t->items[at] = pick_leaf(m, style, only, t->leaves++);
        if (t->is_light && !make_chance(m, 60U)) { /* the few others are more than lanes can do */
            t->items[at].predictor = TIT_PREDICT_GRADIENT;
        }
        return at;
    }
    idea q = pick_question(m, style, t);
    if (depth == 0U && style == MAKE_TREE_NUMBERS && make_chance(m, 2U)) { /* palettes have leaves of their own */
        q = (idea){.property = TIT_CHANNEL, .second = TIT_READ_LEAF, .is_one_sided = true};
    }
    q.far = add_idea(m, t, style, only, depth + 1U);
    const bool ends = q.property == TIT_CHANNEL && style == MAKE_TREE_NUMBERS;
    if (ends && t->count + 2U * DEEPEST < MOST_IDEAS && make_chance(m, 2U)) {
        q.near = add_columns(m, t, depth);
    } else {
        q.near = add_idea(m, t, style, only, ends ? DEEPEST : depth + 1U);
    }
    t->items[at] = q;
    return at;
}

/* What is known about a property at a node, from the questions above it. */
static void find_range(const make_tree *t, uint32_t node, int16_t property, int64_t *least, int64_t *most) {
    *least = INT64_MIN;
    *most = INT64_MAX;
    for (uint32_t i = node; i != 0U; i = t->parents[i]) {
        const tit_read_node *above = &t->nodes[t->parents[i]];
        if (above->property != property) {
            continue;
        }
        if (above->next == i) {
            *least = ((int64_t)above->value + 1 > *least) ? (int64_t)above->value + 1 : *least;
        } else {
            *most = (above->value < *most) ? above->value : *most;
        }
    }
}

/* The questions of an idea in their order: each side of the first property, then each of the second, and so on. */
static bool find_question(const idea *q, uint32_t step, int16_t *property, int32_t *limit) {
    const uint32_t sides = q->is_one_sided ? 1U : 2U;
    const int16_t properties[4] = {q->property, q->second, TIT_RIGHT_SLOPE, TIT_UPPER_SLOPE};
    const uint32_t count = q->has_four ? 4U : (q->second != TIT_READ_LEAF) ? 2U : 1U;
    if (step >= count * sides) {
        return false;
    }
    *property = properties[step / sides];
    *limit = (step % sides == 0U) ? q->middle + q->limit : q->middle - q->limit - 1;
    return true;
}

/* Where to go on after an answer. The answer of the second side is far when it is no. */
static waiting_node go_on(const idea_tree *t, waiting_node at, bool is_above) {
    const idea *q = &t->items[at.idea];
    const bool is_first_side = q->is_one_sided || at.step % 2U == 0U;
    if (is_above == is_first_side) {
        return (waiting_node){.idea = q->far};
    }
    return (waiting_node){.idea = at.idea, .step = at.step + 1U};
}

/* Skips questions whose answer is known; what is left is a question that can go both ways, or a leaf. */
static waiting_node settle(const idea_tree *ideas, const make_tree *t, uint32_t node, waiting_node at) {
    for (;;) {
        const idea *q = &ideas->items[at.idea];
        int16_t property;
        int32_t limit;
        if (q->property == TIT_READ_LEAF) {
            return at;
        }
        if (!find_question(q, at.step, &property, &limit)) {
            at = (waiting_node){.idea = q->near};
            continue;
        }
        int64_t least;
        int64_t most;
        find_range(t, node, property, &least, &most);
        if (least <= limit && most > limit) {
            return at;
        }
        at = go_on(ideas, at, least > limit);
    }
}

bool make_writer_tree(maker *m, make_tree_style style, make_tree *t) {
    static const uint8_t only[3] = {TIT_PREDICTORS, TIT_PREDICT_SELECT, TIT_PREDICT_GRADIENT};
    idea_tree *ideas = make_alloc(m, 1U, sizeof *ideas);
    waiting_node *waiting = make_alloc(m, MAKE_NODES + 2U, sizeof *waiting);
    uint32_t *first = make_alloc(m, MOST_IDEAS, sizeof *first); /* leaf in the file for each one of the ideas */
    const bool has_runs = style == MAKE_TREE_RUNS;
    style = has_runs ? MAKE_TREE_NUMBERS : style;
    ideas->photo_question = PHOTO_QUESTIONS;
    ideas->is_light = style == MAKE_TREE_PHOTO && make_chance(m, 3U);
    if (style == MAKE_TREE_PHOTO && make_chance(m, 3U)) {
        ideas->photo_question = PHOTO_QUESTIONS - 1U - make_pick(m, 2U);
    }
    for (uint32_t i = 0; i < RIGHT_LIMITS && style >= MAKE_TREE_SLOPES; ++i) {
        ideas->right_limits[i] = (int32_t)make_pick(m, 20U);
    }
    (void)add_idea(m, ideas, style, only[has_runs ? 1U + make_pick(m, 2U) : make_pick(m, 3U)], 0U);
    for (uint32_t i = 0; i < MOST_IDEAS; ++i) {
        first[i] = NO_LEAF;
    }
    t->is_plain = true;
    t->count = 1U;
    t->leaves = 0;
    for (uint32_t i = 0; i < t->count; ++i) {
        const waiting_node at = settle(ideas, t, i, waiting[i]);
        const idea *q = &ideas->items[at.idea];
        if (q->property == TIT_READ_LEAF) {
            first[q->leaf] = (first[q->leaf] == NO_LEAF) ? t->leaves : first[q->leaf];
            t->twins[t->leaves] = first[q->leaf];
            t->nodes[i] = (tit_read_node){
                .property = TIT_READ_LEAF, .next = t->leaves++, .value = q->offset, .predictor = q->predictor};
            continue;
        }
        if (t->count + 2U > MAKE_SOME_NODES) {
            return false;
        }
        int16_t property = 0;
        int32_t limit = 0;
        CHECK(find_question(q, at.step, &property, &limit));
        t->nodes[i] = (tit_read_node){.property = property, .value = limit, .next = t->count};
        t->parents[t->count] = t->parents[t->count + 1U] = i;
        waiting[t->count] = go_on(ideas, at, true);
        waiting[t->count + 1U] = go_on(ideas, at, false);
        t->count += 2U;
    }
    return true;
}
