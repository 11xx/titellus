#include <assert.h>

#include "read_leaf_sets.h"

enum {
    MOST_LIMITS = 255, /* of one value */
    REACH = TIT_SET_REACH,
    VECTOR_WORDS = 4,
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
    uint32_t words; /* of a set */
    uint32_t earlier; /* channels that are there */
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

static void remove_leaves(uint64_t *set, uint32_t first, uint32_t count) {
    for (uint32_t w = first / 64U; w <= (first + count - 1U) / 64U; ++w) {
        const uint32_t from = (first > w * 64U) ? first - w * 64U : 0U;
        const uint32_t to = (first + count < (w + 1U) * 64U) ? first + count - w * 64U : 64U;
        set[w] &= ~((UINT64_MAX >> (64U - (to - from))) << from);
    }
}

/* Leaves in a set what a question lets through when its property has this value. */
static void answer(const maker *m, uint32_t node, int64_t value, uint64_t *set) {
    const tit_read_node *n = &m->tree->nodes[node];
    const uint32_t wrong = n->next + ((value > n->value) ? 1U : 0U);
    remove_leaves(set, m->first_leaf[wrong], m->leaves[wrong]);
}

static int64_t value_in_level(const limit_list *list, uint32_t level) {
    return (level < list->count) ? list->of[level] : (list->count > 0U) ? (int64_t)list->of[list->count - 1U] + 1 : 0;
}

/* Puts all leaves of the tree into a set. */
static void fill_set(const maker *m, uint64_t *set) {
    const uint32_t all = m->words * 64U;
    memset(set, 0xFF, m->words * sizeof *set);
    if (m->leaves[0] < all) {
        remove_leaves(set, m->leaves[0], all - m->leaves[0]);
    }
}

static uint32_t steps_of(const maker *m, int32_t axis) {
    return (axis >= 0) ? m->values[axis].count + 1U : 1U;
}

/* Fills a list with the set of each level of a value. */
static void fill_axis(const maker *m, int32_t axis, uint64_t *sets) {
    const uint32_t steps = steps_of(m, axis);
    for (uint32_t i = 0; i < steps; ++i) {
        fill_set(m, sets + (size_t)i * m->words);
    }
    for (uint32_t i = 0; i < m->tree->count; ++i) {
        const int16_t property = m->tree->nodes[i].property;
        bool is_size;
        if (property < 0 || axis_of(property, &is_size) != axis) {
            continue;
        }
        for (uint32_t k = 0; k < steps; ++k) {
            const int64_t value = value_in_level(&m->values[axis], k);
            answer(m, i, (is_size && value < 0) ? -value : value, sets + (size_t)k * m->words);
        }
    }
}

/* Fills a table for pairs of levels of two values. The sets of the first one alone come first. */
static void fill_pairs(const maker *m, int32_t first, int32_t second, uint64_t *sets) {
    const size_t row = (size_t)steps_of(m, first) * m->words;
    const uint32_t rows = steps_of(m, second);
    uint64_t own[(MOST_LIMITS + 1) * TIT_SET_MOST_WORDS];
    fill_axis(m, first, sets);
    fill_axis(m, second, own);
    for (uint32_t k = rows; k-- > 0U;) {
        for (size_t i = 0; i < row; ++i) {
            sets[k * row + i] = sets[i] & own[k * m->words + i % m->words];
        }
    }
}

static void fill_levels(const limit_list *list, uint32_t start, uint32_t step, uint16_t *levels) {
    int32_t from = -REACH;
    for (uint32_t i = 0; i <= list->count; ++i) {
        const int32_t last = (i < list->count) ? list->of[i] : REACH;
        for (; from <= last; ++from) {
            levels[from + REACH] = (uint16_t)(start + i * step);
        }
    }
}

static void fill_stretches(const maker *m, tit_property property, const limit_list *list, uint32_t place,
                           uint64_t *sets, tit_set_stretch *to) {
    for (uint32_t i = 0; i <= list->count; ++i, place += m->words) {
        to[i].last = (i < list->count) ? (uint32_t)list->of[i] : UINT32_MAX;
        to[i].place = place;
        fill_set(m, sets + place);
        for (uint32_t k = 0; k < m->tree->count; ++k) {
            if (m->tree->nodes[k].property == (int16_t)property) {
                answer(m, k, value_in_level(list, i), sets + place);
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

static const int8_t pair_axes[TIT_SET_PAIRS][2] = {
    [TIT_PAIR_LEFT] = {TIT_SET_LEFT, TIT_SET_OUTER_SLOPE},
    [TIT_PAIR_GRADIENT] = {TIT_SET_GRADIENT, TIT_SET_LEFT_SLOPE},
    [TIT_PAIR_MISS] = {TIT_SET_LEFT_LESS_GUESS, TIT_SET_WEIGHTED_ERROR},
    [TIT_PAIR_UP] = {TIT_SET_UP, TIT_SET_UPPER_SLOPE},
    [TIT_PAIR_SLOPES] = {TIT_SET_UP_SLOPE, TIT_SET_RIGHT_SLOPE},
    [TIT_PAIR_BEFORE] = {TIT_SET_BEFORE_VALUES, TIT_SET_BEFORE_VALUES + 1},
    [TIT_PAIR_BEFORE + 1] = {TIT_SET_BEFORE_VALUES + 2, TIT_SET_BEFORE_VALUES + 3},
    [TIT_PAIR_BEFORE + 2] = {TIT_SET_BEFORE_VALUES + 4, TIT_SET_BEFORE_VALUES + 5},
};

/* Leaves out of the sets for rows what is not in another one. */
static void meet_rows(const maker *m, const uint64_t *set, uint64_t *rows) {
    for (uint32_t i = 0; i < (m->rows.count + 1U) * m->words; ++i) {
        rows[i] &= set[i % m->words];
    }
}

/* How many levels of a value lie below zero. */
static uint32_t level_of_zero(const limit_list *list) {
    uint32_t level = 0;
    while (level < list->count && list->of[level] < 0) {
        level += 1U;
    }
    return level;
}

static titellus_status make_sets(tit_guard *guard, const maker *m, uint32_t log_alphabet, tit_leaf_sets **sets) {
    const size_t stretches = (size_t)m->rows.count + m->columns.count + 2U;
    size_t count = stretches;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        count += (size_t)steps_of(m, pair_axes[i][0]) * steps_of(m, pair_axes[i][1]);
    }
    if (count * m->words > UINT16_MAX) {
        return TITELLUS_OK;
    }
    const size_t room = (count * m->words + VECTOR_WORDS) * sizeof(uint64_t) + stretches * sizeof(tit_set_stretch);
    tit_leaf_sets *s = tit_guard_alloc(guard, sizeof *s + room, 1U);
    if (s == NULL || !tit_guard_spend(guard, count * m->words + TIT_SET_VALUES)) {
        tit_guard_free(guard, s);
        return tit_guard_status(guard);
    }
    s->words = m->words;
    s->predictors = m->tree->predictors;
    s->earlier = m->earlier;
    s->asked = 0;
    s->sets = s->room + (VECTOR_WORDS - (uintptr_t)(void *)s->room / sizeof(uint64_t) % VECTOR_WORDS) % VECTOR_WORDS;
    s->rows = (tit_set_stretch *)(void *)(s->sets + count * m->words);
    s->columns = s->rows + m->rows.count + 1U;
    uint32_t place = 0;
    fill_stretches(m, TIT_ROW, &m->rows, place, s->sets, s->rows);
    place += (m->rows.count + 1U) * m->words;
    fill_stretches(m, TIT_COLUMN, &m->columns, place, s->sets, s->columns);
    if (m->columns.count == 0U) {
        meet_rows(m, s->sets + place, s->sets);
        s->columns = NULL;
    }
    place += (m->columns.count + 1U) * m->words;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        const int32_t first = pair_axes[i][0];
        const int32_t second = pair_axes[i][1];
        const uint32_t steps = steps_of(m, first);
        fill_pairs(m, first, second, s->sets + place);
        s->asked |= (steps * steps_of(m, second) > 1U) ? 1U << i : 0U;
        if (i < TIT_PAIR_BEFORE + s->earlier) {
            fill_levels(&m->values[first], place, m->words, s->levels[first]);
            fill_levels(&m->values[second], 0U, steps * m->words, s->levels[second]);
        } else { /* channels that are not there count as zero */
            const uint32_t set = level_of_zero(&m->values[first]) + steps * level_of_zero(&m->values[second]);
            meet_rows(m, s->sets + place + (size_t)set * m->words, s->sets);
        }
        place += steps * steps_of(m, second) * m->words;
    }
    fill_answers(m, log_alphabet, s);
    *sets = s;
    return TITELLUS_OK;
}

titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_read_tree *tree, uint32_t earlier, uint32_t log_alphabet,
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
        m->earlier = earlier;
        m->first_leaf = numbers;
        m->leaves = numbers + tree->count;
        if (add_questions(m)) {
            const uint32_t words = (number_leaves(m) + 63U) / 64U;
            m->words = (words == 1U) ? 1U : (words + VECTOR_WORDS - 1U) / VECTOR_WORDS * VECTOR_WORDS;
            status = make_sets(guard, m, log_alphabet, sets);
        }
    }
    tit_guard_free(guard, numbers);
    tit_guard_free(guard, m);
    return status;
}

void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets) {
    tit_guard_free(guard, sets);
}
