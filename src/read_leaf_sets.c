#include <assert.h>

#include "read_leaf_sets.h"

enum {
    MOST_LIMITS = 255, /* of one value */
    MOST_PAIRS = 2047, /* of levels, so that a place in their table fits into 16 bits */
    REACH = TIT_SET_REACH,
    VALUES = 2 * REACH + 1,
    SET_BYTES = sizeof(tit_leaf_set),
};

/* The values at which answers change, in order: each is the last one of its level. */
typedef struct limit_list {
    int32_t of[MOST_LIMITS];
    uint32_t count;
} limit_list;

typedef struct maker {
    const tit_read_tree *tree;
    limit_list values[TIT_SET_AXES];
    limit_list rows;
    limit_list columns;
    uint32_t *first_leaf; /* of all below a node */
    uint32_t *leaves; /* below it */
} maker;

/* What a question is about: a value, or its size. */
static int32_t axis_of(int16_t property, bool *is_size) {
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

static bool add_limit(limit_list *list, int64_t limit, int64_t least, int64_t most) {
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
    if (list->count == MOST_LIMITS) {
        return false;
    }
    memmove(list->of + at + 1U, list->of + at, (list->count - at) * sizeof *list->of);
    list->of[at] = (int32_t)limit;
    list->count += 1U;
    return true;
}

static bool add_question(maker *m, const tit_read_node *n) {
    if (n->property == TIT_ROW || n->property == TIT_COLUMN) {
        return add_limit((n->property == TIT_ROW) ? &m->rows : &m->columns, n->value, 0, INT32_MAX);
    }
    bool is_size;
    const int32_t axis = axis_of(n->property, &is_size);
    if (axis < 0) {
        return false;
    }
    limit_list *list = &m->values[axis];
    if (axis == TIT_SET_WEIGHTED_ERROR && (n->value < -REACH || n->value >= REACH)) {
        return false; /* errors may go beyond, where they are taken for the last ones within */
    }
    if (is_size && n->value < 0) {
        return true;
    }
    return add_limit(list, n->value, -REACH, REACH) &&
           (!is_size || add_limit(list, -(int64_t)n->value - 1, -REACH, REACH));
}

static bool add_questions(maker *m) {
    uint32_t leaves = 0;
    for (uint32_t i = 0; i < m->tree->count; ++i) {
        const tit_read_node *n = &m->tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            leaves += 1U;
            if (leaves > TIT_SET_LEAVES || n->multiplier != 1U) {
                return false;
            }
        } else if (!add_question(m, n)) {
            return false;
        }
    }
    return true;
}

/* Numbers the leaves so that those below each node follow one another. */
static uint32_t number_leaves(maker *m) {
    const tit_read_node *nodes = m->tree->nodes;
    for (uint32_t i = m->tree->count; i-- > 0U;) {
        m->leaves[i] =
            (nodes[i].property == TIT_READ_LEAF) ? 1U : m->leaves[nodes[i].next] + m->leaves[nodes[i].next + 1U];
    }
    m->first_leaf[0] = 0;
    for (uint32_t i = 0; i < m->tree->count; ++i) {
        if (nodes[i].property != TIT_READ_LEAF) {
            m->first_leaf[nodes[i].next] = m->first_leaf[i];
            m->first_leaf[nodes[i].next + 1U] = m->first_leaf[i] + m->leaves[nodes[i].next];
        }
    }
    return m->leaves[0];
}

static void remove_leaves(tit_leaf_set *set, uint32_t first, uint32_t count) {
    for (uint32_t w = first / 64U; w <= (first + count - 1U) / 64U; ++w) {
        const uint32_t from = (first > w * 64U) ? first - w * 64U : 0U;
        const uint32_t to = (first + count < (w + 1U) * 64U) ? first + count - w * 64U : 64U;
        set->of[w] &= ~((UINT64_MAX >> (64U - (to - from))) << from);
    }
}

/* Leaves in a set what a question lets through when its property has this value. */
static void answer(const maker *m, uint32_t node, int64_t value, tit_leaf_set *set) {
    const tit_read_node *n = &m->tree->nodes[node];
    const uint32_t wrong = n->next + ((value > n->value) ? 1U : 0U);
    remove_leaves(set, m->first_leaf[wrong], m->leaves[wrong]);
}

static int64_t value_in_level(const limit_list *list, uint32_t level) {
    return (level < list->count) ? list->of[level] : (list->count > 0U) ? (int64_t)list->of[list->count - 1U] + 1 : 0;
}

/* All leaves of the tree. */
static tit_leaf_set full_set(const maker *m) {
    tit_leaf_set set;
    memset(&set, 0xFF, sizeof set);
    if (m->leaves[0] < TIT_SET_LEAVES) {
        remove_leaves(&set, m->leaves[0], TIT_SET_LEAVES - m->leaves[0]);
    }
    return set;
}

static void meet(tit_leaf_set *set, const tit_leaf_set *other) {
    for (uint32_t w = 0; w < TIT_SET_WORDS; ++w) {
        set->of[w] &= other->of[w];
    }
}

/* Fills a table for pairs of levels of two values, or of one when second is negative. */
static void fill_pairs(const maker *m, int32_t first, int32_t second, tit_leaf_set *sets) {
    const uint32_t steps = m->values[first].count + 1U;
    const uint32_t count = steps * ((second >= 0) ? m->values[second].count + 1U : 1U);
    for (uint32_t i = 0; i < count; ++i) {
        sets[i] = full_set(m);
    }
    for (uint32_t i = 0; i < m->tree->count; ++i) {
        const int16_t property = m->tree->nodes[i].property;
        bool is_size;
        const int32_t axis = (property >= 0) ? axis_of(property, &is_size) : -1;
        if (axis < 0 || (axis != first && axis != second)) {
            continue;
        }
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t level = (axis == first) ? k % steps : k / steps;
            const int64_t value = value_in_level(&m->values[axis], level);
            answer(m, i, (is_size && value < 0) ? -value : value, &sets[k]);
        }
    }
}

static void fill_levels(const limit_list *list, uint32_t step, uint16_t *levels) {
    int32_t from = -REACH;
    for (uint32_t i = 0; i <= list->count; ++i) {
        const int32_t last = (i < list->count) ? list->of[i] : REACH;
        const uint16_t place = (uint16_t)(i * step * SET_BYTES);
        for (; from <= last; ++from) {
            levels[from + REACH] = place;
        }
    }
}

static void fill_stretches(const maker *m, tit_property property, const limit_list *list, tit_set_stretch *to) {
    for (uint32_t i = 0; i <= list->count; ++i) {
        to[i].last = (i < list->count) ? (uint32_t)list->of[i] : UINT32_MAX;
        to[i].set = full_set(m);
        for (uint32_t k = 0; k < m->tree->count; ++k) {
            if (m->tree->nodes[k].property == (int16_t)property) {
                answer(m, k, value_in_level(list, i), &to[i].set);
            }
        }
    }
}

static void fill_answers(const maker *m, uint32_t log_alphabet, tit_leaf_sets *s) {
    for (uint32_t i = 0; i < m->tree->count; ++i) {
        const tit_read_node *n = &m->tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            s->answers[m->first_leaf[i]] = (tit_leaf_answer){
                .first = n->next << log_alphabet,
                .offset = n->value,
                .predictor = n->predictor,
                .code = n->next,
            };
        }
    }
}

/* The two values of each table. */
static const int8_t pair_axes[TIT_SET_PAIRS][2] = {
    {TIT_SET_LEFT, TIT_SET_OUTER_SLOPE},
    {TIT_SET_GRADIENT, TIT_SET_LEFT_SLOPE},
    {TIT_SET_LEFT_LESS_GUESS, TIT_SET_WEIGHTED_ERROR},
    {TIT_SET_UP, TIT_SET_UPPER_SLOPE},
    {TIT_SET_UP_SLOPE, TIT_SET_RIGHT_SLOPE},
    {TIT_SET_BEFORE_VALUES, TIT_SET_BEFORE_VALUES + 1},
    {TIT_SET_BEFORE_VALUES + 2, TIT_SET_BEFORE_VALUES + 3},
    {TIT_SET_BEFORE_VALUES + 4, TIT_SET_BEFORE_VALUES + 5},
};

static uint32_t pair_count(const maker *m, uint32_t pair) {
    const int32_t second = pair_axes[pair][1];
    return (m->values[pair_axes[pair][0]].count + 1U) * ((second >= 0) ? m->values[second].count + 1U : 1U);
}

static titellus_status make_sets(tit_guard *guard, const maker *m, uint32_t log_alphabet, tit_leaf_sets **sets) {
    size_t tables = (size_t)m->rows.count + m->columns.count + 2U;
    size_t work = tables;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        const uint32_t count = pair_count(m, i);
        if (count > MOST_PAIRS) {
            return TITELLUS_OK;
        }
        tables += count;
    }
    work = tables / 16U * m->tree->count + VALUES;
    const size_t axes = TIT_SET_AXES;
    const size_t bytes = tables * sizeof(tit_set_stretch) + axes * VALUES * sizeof(uint16_t) + SET_BYTES;
    tit_leaf_sets *s = tit_guard_calloc(guard, 1U, sizeof *s);
    uint8_t *memory = tit_guard_alloc(guard, bytes, 1U);
    if (s == NULL || memory == NULL || !tit_guard_spend(guard, work)) {
        tit_guard_free(guard, s);
        tit_guard_free(guard, memory);
        return tit_guard_status(guard);
    }
    s->memory = memory;
    s->words = (m->leaves[0] + 63U) / 64U;
    s->predictors = m->tree->predictors;
    s->earlier = m->tree->earlier;
    s->rows = (tit_set_stretch *)(void *)memory;
    s->columns = s->rows + m->rows.count + 1U;
    fill_stretches(m, TIT_ROW, &m->rows, s->rows);
    fill_stretches(m, TIT_COLUMN, &m->columns, s->columns);
    const uintptr_t behind = (uintptr_t)(s->columns + m->columns.count + 1U);
    tit_leaf_set *next =
        (tit_leaf_set *)(void *)(memory + (behind + SET_BYTES - 1U) / SET_BYTES * SET_BYTES - (uintptr_t)memory);
    tit_leaf_set always = s->columns[0].set;
    if (m->columns.count > 0U) {
        always = full_set(m);
    } else {
        s->columns = NULL;
    }
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        const uint32_t count = pair_count(m, i);
        s->pairs[i] = next;
        s->uses[i] = count > 1U;
        fill_pairs(m, pair_axes[i][0], pair_axes[i][1], next);
        if (count == 1U) {
            meet(&always, next);
        }
        next += count;
    }
    for (uint32_t i = 0; i <= m->rows.count; ++i) {
        meet(&s->rows[i].set, &always);
    }
    uint16_t *levels = (uint16_t *)(void *)next;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        for (uint32_t k = 0; k < 2U && pair_axes[i][k] >= 0; ++k) {
            const int32_t axis = pair_axes[i][k];
            fill_levels(&m->values[axis], (k == 0U) ? 1U : m->values[pair_axes[i][0]].count + 1U, levels);
            s->levels[axis] = levels;
            levels += VALUES;
        }
    }
    fill_answers(m, log_alphabet, s);
    *sets = s;
    return TITELLUS_OK;
}

titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_read_tree *tree, uint32_t log_alphabet,
                                   tit_leaf_sets **sets) {
    *sets = NULL;
    if (tree->count > 2U * TIT_SET_LEAVES || tree->earlier > TIT_SET_BEFORE) {
        return TITELLUS_OK;
    }
    maker *m = tit_guard_calloc(guard, 1U, sizeof *m);
    uint32_t *numbers = tit_guard_alloc(guard, 2U * (size_t)tree->count, sizeof *numbers);
    titellus_status status = tit_guard_status(guard);
    if (m != NULL && numbers != NULL) {
        m->tree = tree;
        m->first_leaf = numbers;
        m->leaves = numbers + tree->count;
        if (add_questions(m)) {
            (void)number_leaves(m);
            status = make_sets(guard, m, log_alphabet, sets);
        }
    }
    tit_guard_free(guard, numbers);
    tit_guard_free(guard, m);
    return status;
}

void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets) {
    if (sets != NULL) {
        tit_guard_free(guard, sets->memory);
        tit_guard_free(guard, sets);
    }
}
