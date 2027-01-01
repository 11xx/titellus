#include "read_leaf_parts.h"

enum {
    REACH = TIT_SET_REACH,
    WORD = 64,
    MOST_SETS = 1 << 18, /* in all tables */
    VALUES = TIT_SET_AXES + 2, /* with row and column */
};

/* Leaves, or levels, that follow one another. */
typedef struct range {
    uint32_t first;
    uint32_t end;
} range;

/* What a question rules out. */
typedef struct question {
    range no; /* the places in a table of levels at which the answer is no; at others of the value it is yes */
    range steps; /* of all levels of the value */
    range if_no; /* leaves that go when it is no */
    range if_yes;
} question;

typedef struct maker {
    const tit_questions *of;
    range parts[TIT_PART_TABLES]; /* one for each bit of the first table */
    range words[TIT_PART_TABLES]; /* one for each other table */
    uint32_t part_words[TIT_PART_TABLES]; /* the word that holds a part */
    uint32_t part_count;
    uint32_t word_count;
    uint32_t bases[VALUES]; /* the place of the first level of each value */
    uint32_t sets;
    question *questions;
    uint32_t question_count;
    uint64_t *falls; /* for each place, what is ruled out before it, */
    uint64_t *rises; /* and what from it on, both as far as the levels of the value go */
} maker;

/* Cuts the tree into the largest subtrees that fit into a word, and fills words with them. */
static bool cut_tree(maker *m, uint32_t *stack) {
    const tit_questions *q = m->of;
    uint32_t top = 0;
    uint32_t parts = 0;
    stack[top++] = 0;
    while (top > 0U) {
        const uint32_t node = stack[--top];
        const range r = {q->first_leaf[node], q->first_leaf[node] + q->leaves[node]};
        if (q->leaves[node] > WORD) {
            stack[top++] = q->tree->nodes[node].next + 1U;
            stack[top++] = q->tree->nodes[node].next;
            continue;
        }
        if (m->word_count == 0U || r.end - m->words[m->word_count - 1U].first > WORD) {
            if (m->word_count == TIT_PART_TABLES) {
                return false;
            }
            m->words[m->word_count++].first = r.first;
        }
        m->words[m->word_count - 1U].end = r.end;
        if (parts < TIT_PART_TABLES) {
            m->parts[parts] = r;
            m->part_words[parts] = m->word_count - 1U;
        }
        parts += 1U;
    }
    m->part_count = parts;
    if (parts > TIT_PART_TABLES) { /* too many to tell apart, so words stand for them */
        m->part_count = m->word_count;
        for (uint32_t i = 0; i < m->word_count; ++i) {
            m->parts[i] = m->words[i];
            m->part_words[i] = i;
        }
    }
    return true;
}

static uint64_t bits_between(uint32_t from, uint32_t end) {
    return (from < end) ? UINT64_MAX >> (WORD - (end - from)) << from : 0U;
}

/* The bits of a table that stand for nothing but leaves of a range. Table 0 is the one of parts. */
static uint64_t bits_of_leaves(const maker *m, uint32_t table, range r) {
    if (table > 0U) {
        const range w = m->words[table - 1U];
        const uint32_t from = (r.first > w.first) ? r.first : w.first;
        const uint32_t end = (r.end < w.end) ? r.end : w.end;
        return (from < end) ? bits_between(from - w.first, end - w.first) : 0U;
    }
    uint32_t from = 0;
    while (from < m->part_count && m->parts[from].first < r.first) {
        from += 1U;
    }
    uint32_t end = from;
    while (end < m->part_count && m->parts[end].end <= r.end) {
        end += 1U;
    }
    return bits_between(from, end);
}

static uint32_t levels_up_to(const tit_limits *list, int64_t value) {
    uint32_t low = 0;
    uint32_t high = list->count;
    while (low < high) {
        const uint32_t middle = (low + high) / 2U;
        if (list->of[middle] <= value) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low;
}

static const tit_limits *limits_of(const tit_questions *q, uint32_t value) {
    return (value < TIT_SET_AXES) ? &q->values[value] : (value == TIT_SET_AXES) ? &q->rows : &q->columns;
}

static void list_questions(maker *m) {
    const tit_questions *q = m->of;
    for (uint32_t i = 0; i < q->tree->count; ++i) {
        const tit_read_node *n = &q->tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            continue;
        }
        bool is_size = false;
        const bool is_place = n->property == TIT_ROW || n->property == TIT_COLUMN;
        const uint32_t value = (n->property == TIT_ROW)      ? TIT_SET_AXES
                               : (n->property == TIT_COLUMN) ? TIT_SET_AXES + 1U
                                                             : (uint32_t)tit_axis_of(n->property, &is_size);
        const tit_limits *list = limits_of(q, value);
        const uint32_t base = m->bases[value];
        const uint32_t steps = list->count + 1U;
        const uint32_t middle = q->first_leaf[n->next + 1U];
        range no = {is_size ? levels_up_to(list, -(int64_t)n->value - 1) : 0U,
                    (n->value >= (is_place ? INT32_MAX : REACH)) ? steps : levels_up_to(list, n->value)};
        if (is_size && n->value < 0) {
            no = (range){0U, 0U};
        }
        m->questions[m->question_count++] = (question){
            .no = {base + no.first, base + no.end},
            .steps = {base, base + steps},
            .if_no = {q->first_leaf[n->next], middle},
            .if_yes = {middle, middle + q->leaves[n->next + 1U]},
        };
    }
}

/*
 * Takes out of the sets of a table what questions rule out. What goes at all levels up to some place, or from one on,
 * is only noted there, and then carried along.
 */
static void ask_all(const maker *m, uint32_t table, uint64_t *sets) {
    memset(m->falls, 0, ((size_t)m->sets + 1U) * sizeof *m->falls);
    memset(m->rises, 0, ((size_t)m->sets + 1U) * sizeof *m->rises);
    for (uint32_t i = 0; i < m->question_count; ++i) {
        const question *q = &m->questions[i];
        const uint64_t if_yes = bits_of_leaves(m, table, q->if_yes);
        const uint64_t if_no = bits_of_leaves(m, table, q->if_no);
        if ((if_yes | if_no) == 0U) {
            continue;
        }
        if (q->no.end < q->steps.end) {
            m->rises[q->no.end] |= if_yes;
        }
        if (q->no.first > q->steps.first) {
            m->falls[q->no.first] |= if_yes;
            for (uint32_t k = q->no.first; k < q->no.end; ++k) {
                sets[k] &= ~if_no;
            }
        } else if (q->no.end > q->no.first) {
            m->falls[q->no.end] |= if_no;
        }
    }
    for (uint32_t value = 0; value < VALUES; ++value) {
        const uint32_t base = m->bases[value];
        const uint32_t end = base + limits_of(m->of, value)->count + 1U;
        uint64_t gone = 0;
        for (uint32_t k = base; k < end; ++k) {
            gone |= m->rises[k];
            sets[k] &= ~gone;
        }
        gone = m->falls[end];
        for (uint32_t k = end; k-- > base;) {
            sets[k] &= ~gone;
            gone |= m->falls[k];
        }
    }
}

static void fill_table(const maker *m, uint32_t table, uint64_t *sets) {
    const tit_questions *q = m->of;
    const uint32_t bits = (table == 0U) ? m->part_count : m->words[table - 1U].end - m->words[table - 1U].first;
    for (uint32_t i = 0; i < m->sets; ++i) {
        sets[i] = bits_between(0U, bits);
    }
    ask_all(m, table, sets);
    /* Questions about the column that all columns answer alike leave no stretches, and rule out leaves for all rows. */
    for (uint32_t i = 0; q->columns.count == 0U && i <= q->rows.count; ++i) {
        sets[m->bases[TIT_SET_AXES] + i] &= sets[m->bases[TIT_SET_AXES + 1]];
    }
    /* Channels that are not there count as zero, for all rows. */
    for (uint32_t axis = TIT_SET_BEFORE_VALUES + 2U * q->earlier; axis < TIT_SET_AXES; ++axis) {
        const uint64_t zero = sets[m->bases[axis] + tit_level_of_zero(&q->values[axis])];
        for (uint32_t i = 0; i <= q->rows.count; ++i) {
            sets[m->bases[TIT_SET_AXES] + i] &= zero;
        }
    }
}

static void fill_stretches(const tit_limits *list, uint32_t base, tit_set_stretch *to) {
    for (uint32_t i = 0; i <= list->count; ++i) {
        to[i] = (tit_set_stretch){.last = (i < list->count) ? (uint32_t)list->of[i] : UINT32_MAX, .place = base + i};
    }
}

static void fill_answers(const maker *m, uint32_t log_alphabet, tit_leaf_parts *p) {
    const tit_questions *q = m->of;
    for (uint32_t i = 0; i < m->part_count; ++i) {
        p->starts[i] = (m->part_words[i] + 1U) * m->sets;
        p->first_answers[i] = m->part_words[i] * TIT_PART_ANSWERS;
    }
    for (uint32_t i = 0; i < q->tree->count; ++i) {
        if (q->tree->nodes[i].property == TIT_READ_LEAF) {
            uint32_t word = 0;
            while (m->words[word].end <= q->first_leaf[i]) {
                word += 1U;
            }
            p->answers[word * TIT_PART_ANSWERS + q->first_leaf[i] - m->words[word].first] =
                tit_leaf_answer_of(&q->tree->nodes[i], log_alphabet);
        }
    }
}

static titellus_status make_parts(tit_guard *guard, const maker *m, uint32_t log_alphabet, tit_leaf_parts **parts) {
    const tit_questions *q = m->of;
    const size_t sets = ((size_t)m->word_count + 1U) * m->sets;
    const size_t stretches = (size_t)q->rows.count + q->columns.count + 2U;
    const size_t answers = (size_t)m->word_count * TIT_PART_ANSWERS;
    const size_t room =
        sets * sizeof(uint64_t) + answers * sizeof(tit_leaf_answer) + stretches * sizeof(tit_set_stretch);
    if (!tit_guard_spend(guard, sets + (uint64_t)m->word_count * q->tree->count + TIT_SET_VALUES)) {
        return tit_guard_status(guard);
    }
    tit_leaf_parts *p = tit_guard_alloc(guard, sizeof *p + room, 1U);
    if (p == NULL) {
        return tit_guard_status(guard);
    }
    p->tables = m->word_count;
    p->sets = m->sets;
    p->predictors = q->tree->predictors;
    p->earlier = q->earlier;
    p->answers = (tit_leaf_answer *)(void *)(p->sets_of + sets);
    p->rows = (tit_set_stretch *)(void *)(p->answers + answers);
    p->columns = p->rows + q->rows.count + 1U;
    memset(p->answers, 0, answers * sizeof *p->answers);
    for (uint32_t i = 0; i <= m->word_count; ++i) {
        fill_table(m, i, p->sets_of + (size_t)i * m->sets);
    }
    for (uint32_t i = 0; i < TIT_SET_BEFORE_VALUES + 2U * q->earlier; ++i) {
        tit_fill_levels(&q->values[i], m->bases[i], 1U, p->levels[i]);
    }
    fill_stretches(&q->rows, m->bases[TIT_SET_AXES], p->rows);
    fill_stretches(&q->columns, m->bases[TIT_SET_AXES + 1], p->columns);
    p->columns = (q->columns.count > 0U) ? p->columns : NULL;
    fill_answers(m, log_alphabet, p);
    *parts = p;
    return TITELLUS_OK;
}

titellus_status tit_leaf_parts_open(tit_guard *guard, const tit_questions *questions, uint32_t log_alphabet,
                                    tit_leaf_parts **parts) {
    *parts = NULL;
    maker m = {.of = questions};
    for (uint32_t i = 0; i < VALUES; ++i) {
        m.bases[i] = m.sets;
        m.sets += limits_of(questions, i)->count + 1U;
    }
    const size_t notes = 2U * ((size_t)m.sets + 1U);
    const size_t nodes = questions->tree->count;
    m.falls = tit_guard_alloc(guard, notes * sizeof *m.falls + nodes * sizeof *m.questions, 1U);
    if (m.falls == NULL) {
        return tit_guard_status(guard);
    }
    m.rises = m.falls + m.sets + 1U;
    m.questions = (question *)(void *)(m.falls + notes);
    titellus_status status = TITELLUS_OK;
    if (cut_tree(&m, (uint32_t *)(void *)m.questions) && (m.word_count + 1U) * m.sets <= MOST_SETS) {
        list_questions(&m);
        status = make_parts(guard, &m, log_alphabet, parts);
    }
    tit_guard_free(guard, m.falls);
    return status;
}

void tit_leaf_parts_close(tit_guard *guard, tit_leaf_parts *parts) {
    tit_guard_free(guard, parts);
}
