#include <assert.h>

#include "read_cells.h"

enum {
    MOST_CELLS = 1 << 14,
};

static bool add_limit(tit_limit_list *list, int32_t limit, uint32_t most) {
    uint32_t at = 0;
    while (at < list->count && list->of[at] < limit) {
        at += 1U;
    }
    if (at < list->count && list->of[at] == limit) {
        return true;
    }
    if (list->count == most) {
        return false;
    }
    memmove(list->of + at + 1U, list->of + at, (list->count - at) * sizeof *list->of);
    list->of[at] = limit;
    list->count += 1U;
    return true;
}

static int32_t axis_of(int16_t property) {
    switch (property) {
    case TIT_LEFT_SLOPE:
        return TIT_AXIS_LEFT_SLOPE;
    case TIT_UP_SLOPE:
        return TIT_AXIS_UP_SLOPE;
    case TIT_RIGHT_SLOPE:
        return TIT_AXIS_RIGHT_SLOPE;
    case TIT_LEFT:
        return TIT_AXIS_LEFT;
    case TIT_UP:
        return TIT_AXIS_UP;
    case TIT_ROW:
        return TIT_AXIS_ROW;
    default:
        return -1;
    }
}

bool tit_cells_measure(const tit_read_tree *tree, tit_cells *c) {
    const uint32_t known =
        1U << TIT_PREDICT_ZERO | 1U << TIT_PREDICT_LEFT | 1U << TIT_PREDICT_UP | 1U << TIT_PREDICT_GRADIENT;
    c->selects = tree->predictors == 1U << TIT_PREDICT_SELECT;
    c->alike = c->selects || tree->predictors == 1U << TIT_PREDICT_GRADIENT;
    if ((!c->selects && (tree->predictors & ~known) != 0U) || tree->earlier > 0U) {
        return false;
    }
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF) {
            if (n->multiplier != 1U) {
                return false;
            }
            c->alike = c->alike && n->value == 0;
            continue;
        }
        const int32_t a = axis_of(n->property);
        if (a < 0 || !add_limit(&c->limits[a], n->value, (a < TIT_SLOPES) ? TIT_SLOPE_LIMITS : TIT_MOST_LEVELS)) {
            return false;
        }
    }
    return !(c->selects && !c->alike) && tit_cells_size(c);
}

bool tit_cells_size(tit_cells *c) {
    uint32_t cells = TIT_SLOPE_CELLS;
    for (uint32_t a = 0; a < TIT_AXES; ++a) {
        if (a < TIT_SLOPES) {
            c->sizes[a] = (a == 0U) ? 1U : c->sizes[a - 1U] * 3U;
            continue;
        }
        c->sizes[a] = cells;
        cells *= c->limits[a].count + 1U;
        if (cells > MOST_CELLS) {
            return false;
        }
    }
    c->count = cells;
    return true;
}

/* The levels on each axis that lead to a node. */
typedef struct box {
    uint8_t least[TIT_AXES];
    uint8_t most[TIT_AXES];
    bool is_empty;
} box;

static void fill_box(const tit_cells *c, const box *b, uint64_t value) {
    static_assert(TIT_AXIS_LEFT_SLOPE == 0, "the cells of the first axis lie side by side");
    uint32_t at[TIT_AXES];
    uint32_t cell = 0;
    const uint32_t run = (uint32_t)b->most[0] - b->least[0] + 1U;
    for (uint32_t a = 0; a < TIT_AXES; ++a) {
        at[a] = b->least[a];
        cell += at[a] * c->sizes[a];
    }
    for (uint32_t a = 0; a < TIT_AXES;) {
        for (uint32_t i = 0; i < run; ++i) {
            c->of[cell + i] = value;
        }
        /* The next run of the box: the first axis that is not at its end moves on, those before it start again. */
        for (a = 1; a < TIT_AXES && at[a] == b->most[a]; ++a) {
            cell -= (at[a] - b->least[a]) * c->sizes[a];
            at[a] = b->least[a];
        }
        if (a < TIT_AXES) {
            at[a] += 1U;
            cell += c->sizes[a];
            a = 0;
        }
    }
}

/* Nodes stand before those that they lead to, so one pass finds the boxes of all. */
static void fill_boxes(const tit_cells *c, const tit_read_tree *tree, uint32_t log_alphabet, box *boxes) {
    boxes[0] = (box){0};
    for (uint32_t a = 0; a < TIT_AXES; ++a) {
        boxes[0].most[a] = (uint8_t)c->limits[a].count;
    }
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        const box here = boxes[i];
        if (n->property == TIT_READ_LEAF) {
            if (!here.is_empty) {
                const uint32_t slots = n->next << log_alphabet;
                fill_box(c, &here,
                         (uint64_t)(uint32_t)n->value << 32U | slots << TIT_CELL_PREDICTOR_BITS | n->predictor);
            }
            continue;
        }
        const int32_t a = axis_of(n->property);
        uint8_t level = 0;
        while (c->limits[a].of[level] != n->value) {
            level += 1U;
        }
        box *above = &boxes[n->next];
        box *below = above + 1;
        *above = *below = here;
        above->is_empty = here.is_empty || level >= here.most[a];
        below->is_empty = here.is_empty || level < here.least[a];
        above->least[a] = (level >= here.least[a]) ? (uint8_t)(level + 1U) : here.least[a];
        below->most[a] = (level < here.most[a]) ? level : here.most[a];
    }
}

titellus_status tit_cells_fill(tit_guard *guard, const tit_read_tree *tree, uint32_t log_alphabet, tit_cells *cells) {
    cells->of = tit_guard_calloc(guard, cells->count, sizeof *cells->of);
    box *boxes = tit_guard_alloc(guard, tree->count, sizeof *boxes);
    if (cells->of != NULL && boxes != NULL && tit_guard_spend(guard, (uint64_t)tree->count + cells->count)) {
        fill_boxes(cells, tree, log_alphabet, boxes);
    }
    tit_guard_free(guard, boxes);
    return tit_guard_status(guard);
}
