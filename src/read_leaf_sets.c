#include <assert.h>

#include "read_leaf_sets.h"

enum {
    REACH = TIT_SET_REACH,
    WIDE = 64 * TIT_SET_VECTOR, /* leaves in a vector */
    OWN_WORDS = (TIT_MOST_LIMITS + 1) * TIT_SET_VECTOR, /* for the sets of one value */
};

typedef struct maker {
    const tit_questions *of;
    uint32_t words; /* of a set */
} maker;

static void remove_leaves(uint64_t *set, uint32_t first, uint32_t count) {
    for (uint32_t w = first / 64U; w <= (first + count - 1U) / 64U; ++w) {
        const uint32_t from = (first > w * 64U) ? first - w * 64U : 0U;
        const uint32_t to = (first + count < (w + 1U) * 64U) ? first + count - w * 64U : 64U;
        set[w] &= ~((UINT64_MAX >> (64U - (to - from))) << from);
    }
}

/* Leaves in a set what a question lets through when its property has this value. */
static void answer(const maker *m, uint32_t node, int64_t value, uint64_t *set) {
    const tit_read_node *n = &m->of->tree->nodes[node];
    const uint32_t wrong = n->next + ((value > n->value) ? 1U : 0U);
    remove_leaves(set, m->of->first_leaf[wrong], m->of->leaves[wrong]);
}

static int64_t value_in_level(const tit_limits *list, uint32_t level) {
    return (level < list->count) ? list->of[level] : (list->count > 0U) ? (int64_t)list->of[list->count - 1U] + 1 : 0;
}

/* Puts all leaves of the tree into a set. */
static void fill_set(const maker *m, uint64_t *set) {
    const uint32_t all = m->words * 64U;
    memset(set, 0xFF, m->words * sizeof *set);
    if (m->of->leaves[0] < all) {
        remove_leaves(set, m->of->leaves[0], all - m->of->leaves[0]);
    }
}

static uint32_t steps_of(const maker *m, int32_t axis) {
    return (axis >= 0) ? m->of->values[axis].count + 1U : 1U;
}

/* Fills a list with the set of each level of a value. */
static void fill_axis(const maker *m, int32_t axis, uint64_t *sets) {
    const uint32_t steps = steps_of(m, axis);
    for (uint32_t i = 0; i < steps; ++i) {
        fill_set(m, sets + (size_t)i * m->words);
    }
    for (uint32_t i = 0; i < m->of->tree->count; ++i) {
        const int16_t property = m->of->tree->nodes[i].property;
        bool is_size;
        if (property < 0 || tit_axis_of(property, &is_size) != axis) {
            continue;
        }
        for (uint32_t k = 0; k < steps; ++k) {
            const int64_t value = value_in_level(&m->of->values[axis], k);
            answer(m, i, (is_size && value < 0) ? -value : value, sets + (size_t)k * m->words);
        }
    }
}

/* Fills a table for pairs of levels of two values. The sets of the first one alone come first. */
static void fill_pairs(const maker *m, int32_t first, int32_t second, uint64_t *sets) {
    const size_t row = (size_t)steps_of(m, first) * m->words;
    const uint32_t rows = steps_of(m, second);
    uint64_t own[OWN_WORDS];
    fill_axis(m, first, sets);
    fill_axis(m, second, own);
    for (uint32_t k = rows; k-- > 0U;) {
        for (size_t i = 0; i < row; ++i) {
            sets[k * row + i] = sets[i] & own[k * m->words + i % m->words];
        }
    }
}

static void fill_stretches(const maker *m, tit_property property, const tit_limits *list, uint32_t place,
                           uint64_t *sets, tit_set_stretch *to) {
    for (uint32_t i = 0; i <= list->count; ++i, place += m->words) {
        to[i].last = (i < list->count) ? (uint32_t)list->of[i] : UINT32_MAX;
        to[i].place = place;
        fill_set(m, sets + place);
        for (uint32_t k = 0; k < m->of->tree->count; ++k) {
            if (m->of->tree->nodes[k].property == (int16_t)property) {
                answer(m, k, value_in_level(list, i), sets + place);
            }
        }
    }
}

static void fill_answers(const maker *m, uint32_t log_alphabet, tit_leaf_sets *s) {
    for (uint32_t i = 0; i < m->of->tree->count; ++i) {
        const tit_read_node *n = &m->of->tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            s->answers[m->of->first_leaf[i]] = tit_leaf_answer_of(n, log_alphabet);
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
    for (uint32_t i = 0; i < (m->of->rows.count + 1U) * m->words; ++i) {
        rows[i] &= set[i % m->words];
    }
}

static titellus_status make_sets(tit_guard *guard, const maker *m, uint32_t log_alphabet, tit_leaf_sets **sets) {
    const size_t stretches = (size_t)m->of->rows.count + m->of->columns.count + 2U;
    size_t count = stretches;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        count += (size_t)steps_of(m, pair_axes[i][0]) * steps_of(m, pair_axes[i][1]);
        if (steps_of(m, pair_axes[i][1]) * m->words > OWN_WORDS) {
            return TITELLUS_OK;
        }
    }
    if (count * m->words > UINT16_MAX) {
        return TITELLUS_OK;
    }
    const size_t room = (count * m->words + TIT_SET_VECTOR) * sizeof(uint64_t) + stretches * sizeof(tit_set_stretch);
    tit_leaf_sets *s = tit_guard_alloc(guard, sizeof *s + room, 1U);
    if (s == NULL || !tit_guard_spend(guard, count * m->words + TIT_SET_VALUES)) {
        tit_guard_free(guard, s);
        return tit_guard_status(guard);
    }
    s->words = m->words;
    s->predictors = m->of->tree->predictors;
    s->earlier = m->of->earlier;
    s->asked = 0;
    s->sets =
        s->room + (TIT_SET_VECTOR - (uintptr_t)(void *)s->room / sizeof(uint64_t) % TIT_SET_VECTOR) % TIT_SET_VECTOR;
    s->rows = (tit_set_stretch *)(void *)(s->sets + count * m->words);
    s->columns = s->rows + m->of->rows.count + 1U;
    uint32_t place = 0;
    fill_stretches(m, TIT_ROW, &m->of->rows, place, s->sets, s->rows);
    place += (m->of->rows.count + 1U) * m->words;
    fill_stretches(m, TIT_COLUMN, &m->of->columns, place, s->sets, s->columns);
    if (m->of->columns.count == 0U) {
        meet_rows(m, s->sets + place, s->sets);
        s->columns = NULL;
    }
    place += (m->of->columns.count + 1U) * m->words;
    for (uint32_t i = 0; i < TIT_SET_PAIRS; ++i) {
        const int32_t first = pair_axes[i][0];
        const int32_t second = pair_axes[i][1];
        const uint32_t steps = steps_of(m, first);
        fill_pairs(m, first, second, s->sets + place);
        if (steps * steps_of(m, second) > 1U) {
            s->asked |= 1U << i;
        } else { /* questions with the same answer for all that there is still rule out leaves, and readers skip this */
            meet_rows(m, s->sets + place, s->sets);
        }
        if (i < TIT_PAIR_BEFORE + s->earlier) {
            tit_fill_levels(&m->of->values[first], place, m->words, s->levels[first]);
            tit_fill_levels(&m->of->values[second], 0U, steps * m->words, s->levels[second]);
        } else { /* channels that are not there count as zero */
            const uint32_t set =
                tit_level_of_zero(&m->of->values[first]) + steps * tit_level_of_zero(&m->of->values[second]);
            meet_rows(m, s->sets + place + (size_t)set * m->words, s->sets);
        }
        place += steps * steps_of(m, second) * m->words;
    }
    fill_answers(m, log_alphabet, s);
    *sets = s;
    return TITELLUS_OK;
}

titellus_status tit_leaf_sets_open(tit_guard *guard, const tit_questions *questions, uint32_t log_alphabet,
                                   tit_leaf_sets **sets) {
    *sets = NULL;
    const uint32_t leaves = questions->leaves[0];
    if (leaves > 64U * TIT_SET_WORDS) {
        return TITELLUS_OK;
    }
    const maker m = {.of = questions, .words = (leaves <= 64U) ? 1U : (leaves + WIDE - 1U) / WIDE * TIT_SET_VECTOR};
    return make_sets(guard, &m, log_alphabet, sets);
}

void tit_leaf_sets_close(tit_guard *guard, tit_leaf_sets *sets) {
    tit_guard_free(guard, sets);
}
