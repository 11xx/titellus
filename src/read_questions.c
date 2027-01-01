#include "read_questions.h"

enum {
    REACH = TIT_SET_REACH,
};

int32_t tit_axis_of(int16_t property, bool *is_size) {
    *is_size = property == TIT_UP_SIZE || property == TIT_LEFT_SIZE ||
               (property >= TIT_BEFORE && (property - TIT_BEFORE) % 2 == 0);
    switch (property) {
    case TIT_LEFT:
    case TIT_LEFT_SIZE:
        return TIT_SET_LEFT;
    case TIT_UP:
    case TIT_UP_SIZE:
        return TIT_SET_UP;
    case TIT_LEFT_LESS_GUESS:
        return TIT_SET_LEFT_LESS_GUESS;
    case TIT_WEIGHTED_ERROR:
        return TIT_SET_WEIGHTED_ERROR;
    case TIT_GRADIENT:
        return TIT_SET_GRADIENT;
    case TIT_LEFT_SLOPE:
        return TIT_SET_LEFT_SLOPE;
    case TIT_UP_SLOPE:
        return TIT_SET_UP_SLOPE;
    case TIT_RIGHT_SLOPE:
        return TIT_SET_RIGHT_SLOPE;
    case TIT_UPPER_SLOPE:
        return TIT_SET_UPPER_SLOPE;
    case TIT_OUTER_SLOPE:
        return TIT_SET_OUTER_SLOPE;
    default:
        return (property >= TIT_BEFORE && property < TIT_BEFORE + TIT_SET_BEFORE * TIT_BEFORE_PROPERTIES)
                   ? TIT_SET_BEFORE_VALUES + (property - TIT_BEFORE) / 2
                   : -1;
    }
}

static bool add_limit(tit_limits *list, int64_t limit, int64_t least, int64_t most) {
    if (limit < least || limit >= most) {
        return true; /* all that there is lies on one side */
    }
    uint32_t at = list->count;
    while (at > 0U && list->of[at - 1U] >= limit) {
        at -= 1U;
    }
    if (at < list->count && list->of[at] == limit) {
        return true;
    }
    if (list->count == TIT_MOST_LIMITS) {
        return false;
    }
    memmove(list->of + at + 1U, list->of + at, (list->count - at) * sizeof *list->of);
    list->of[at] = (int32_t)limit;
    list->count += 1U;
    return true;
}

static bool add_question(tit_questions *q, const tit_read_node *n) {
    if (n->property == TIT_ROW || n->property == TIT_COLUMN) {
        return add_limit((n->property == TIT_ROW) ? &q->rows : &q->columns, n->value, 0, INT32_MAX);
    }
    bool is_size;
    const int32_t axis = tit_axis_of(n->property, &is_size);
    if (axis < 0) {
        return false;
    }
    tit_limits *list = &q->values[axis];
    if (axis == TIT_SET_WEIGHTED_ERROR && (n->value < -REACH || n->value >= REACH)) {
        return false; /* errors may go beyond, where they are taken for the last ones within */
    }
    if (is_size && n->value < 0) {
        return true;
    }
    return add_limit(list, n->value, -REACH, REACH) &&
           (!is_size || add_limit(list, -(int64_t)n->value - 1, -REACH, REACH));
}

static bool add_questions(tit_questions *q) {
    uint32_t leaves = 0;
    for (uint32_t i = 0; i < q->tree->count; ++i) {
        const tit_read_node *n = &q->tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            leaves += 1U;
            if (leaves > TIT_SET_LEAVES || n->multiplier != 1U) {
                return false;
            }
        } else if (!add_question(q, n)) {
            return false;
        }
    }
    return true;
}

/* Numbers the leaves so that those below each node follow one another. */
static void number_leaves(tit_questions *q) {
    const tit_read_node *nodes = q->tree->nodes;
    for (uint32_t i = q->tree->count; i-- > 0U;) {
        q->leaves[i] =
            (nodes[i].property == TIT_READ_LEAF) ? 1U : q->leaves[nodes[i].next] + q->leaves[nodes[i].next + 1U];
    }
    q->first_leaf[0] = 0;
    for (uint32_t i = 0; i < q->tree->count; ++i) {
        if (nodes[i].property != TIT_READ_LEAF) {
            q->first_leaf[nodes[i].next] = q->first_leaf[i];
            q->first_leaf[nodes[i].next + 1U] = q->first_leaf[i] + q->leaves[nodes[i].next];
        }
    }
}

void tit_fill_levels(const tit_limits *list, uint32_t start, uint32_t step, uint16_t *levels) {
    int32_t from = -REACH;
    for (uint32_t i = 0; i <= list->count; ++i) {
        const int32_t last = (i < list->count) ? list->of[i] : REACH;
        for (; from <= last; ++from) {
            levels[from + REACH] = (uint16_t)(start + i * step);
        }
    }
}

uint32_t tit_level_of_zero(const tit_limits *list) {
    uint32_t level = 0;
    while (level < list->count && list->of[level] < 0) {
        level += 1U;
    }
    return level;
}

tit_leaf_answer tit_leaf_answer_of(const tit_read_node *leaf, uint32_t log_alphabet) {
    return (tit_leaf_answer){
        .first = leaf->next << log_alphabet,
        .offset = leaf->value,
        .predictor = leaf->predictor,
        .code = leaf->next,
    };
}

titellus_status tit_questions_open(tit_guard *guard, const tit_read_tree *tree, uint32_t earlier,
                                   tit_questions **questions) {
    *questions = NULL;
    if (tree->count > 2U * TIT_SET_LEAVES || tree->earlier > TIT_SET_BEFORE) {
        return TITELLUS_OK;
    }
    tit_questions *q = tit_guard_calloc(guard, 1U, sizeof *q);
    uint32_t *numbers = tit_guard_alloc(guard, 2U * (size_t)tree->count, sizeof *numbers);
    if (q == NULL || numbers == NULL) {
        tit_guard_free(guard, numbers);
        tit_guard_free(guard, q);
        return tit_guard_status(guard);
    }
    q->tree = tree;
    q->earlier = earlier;
    q->first_leaf = numbers;
    q->leaves = numbers + tree->count;
    if (!add_questions(q)) {
        tit_questions_close(guard, q);
        return TITELLUS_OK;
    }
    number_leaves(q);
    *questions = q;
    return TITELLUS_OK;
}

void tit_questions_close(tit_guard *guard, tit_questions *questions) {
    if (questions != NULL) {
        tit_guard_free(guard, questions->first_leaf);
        tit_guard_free(guard, questions);
    }
}
