/*
 * The loops of read_by_sets.c for one processor and one size of sets. Before this is included, TARGET names the
 * processor, WEIGHTED_STEP, WEIGH and LEARN its weighted predictor, PART the type of a set, and PART_WORDS the size of
 * that. ROWS(name) gives functions their own names, and ROWS(load), ROWS(store), ROWS(meet) and ROWS(find), which tells
 * the only bit in a set, are there. Where a parameter sets is 0, leaves come from parts of the tree instead.
 */

/* Puts together what the rows above and earlier channels allow. */
TARGET TIT_NUMBER_INLINE void ROWS(judge_above)(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t earlier,
                                                bool has_columns) {
    const tit_leaf_sets *s = r->sets;
    const uint64_t *sets = s->sets;
    const uint32_t width = r->plane->width;
    const uint32_t last = width - 1U;
    const int32_t *up = row - r->plane->stride;
    const int32_t *up_up = (y > 1U) ? up - r->plane->stride : up;
    const int32_t *here[TIT_SET_BEFORE] = {NULL};
    const int32_t *over[TIT_SET_BEFORE] = {NULL};
    for (uint32_t k = 0; k < earlier; ++k) {
        here[k] = r->earlier[k]->data + (size_t)y * r->earlier[k]->stride;
        over[k] = here[k] - r->earlier[k]->stride;
    }
    const uint64_t *start = sets + s->rows[r->row_stretch].place;
    const tit_set_stretch *column = s->columns;
    uint64_t *to = r->above;
    for (uint32_t x = 0; x < width; ++x, to += PART_WORDS) {
        const int32_t v = up[x];
        const int32_t left = (x > 0U) ? up[x - 1U] : v;
        const int32_t right = (x < last) ? up[x + 1U] : v;
        size_t places[2 + TIT_SET_BEFORE] = {
            place_of(s->levels, TIT_SET_UP, v) + place_of(s->levels, TIT_SET_UPPER_SLOPE, v - up_up[x]),
            place_of(s->levels, TIT_SET_UP_SLOPE, left - v) + place_of(s->levels, TIT_SET_RIGHT_SLOPE, v - right),
        };
        for (uint32_t k = 0; k < earlier; ++k) {
            const tit_set_axis axis = (tit_set_axis)(TIT_SET_BEFORE_VALUES + 2U * k);
            places[2U + k] =
                place_of(s->levels, axis, here[k][x]) + place_of(s->levels, axis + 1, miss_before(here[k], over[k], x));
        }
        if (has_columns) {
            column += (x > column->last) ? 1U : 0U;
        }
        PART set = ROWS(meet)(ROWS(load)(start), ROWS(load)(sets + places[0]));
        set = ROWS(meet)(set, ROWS(load)(sets + places[1]));
        for (uint32_t k = 0; k < earlier; ++k) {
            set = ROWS(meet)(set, ROWS(load)(sets + places[2U + k]));
        }
        if (has_columns) {
            set = ROWS(meet)(set, ROWS(load)(sets + column->place));
        }
        ROWS(store)(to, set);
    }
}

/* Finds the leaf for the sample at x, by its place among the answers. */
TARGET TIT_NUMBER_INLINE uint32_t ROWS(find_leaf)(const row_view *v, const row_cursor *c, uint32_t sets,
                                                  row_kind kind) {
    const ptrdiff_t slope = c->left - c->up_left;
    const size_t places[6] = {
        place_of(v->levels, TIT_SET_LEFT, c->left),
        place_of(v->levels, TIT_SET_OUTER_SLOPE, c->left - c->before),
        place_of(v->levels, TIT_SET_GRADIENT, slope + v->up[c->x]),
        place_of(v->levels, TIT_SET_LEFT_SLOPE, slope),
        place_of(v->levels, TIT_SET_LEFT_LESS_GUESS, c->left - c->guess),
        kind.is_weighted ? place_of(v->levels, TIT_SET_WEIGHTED_ERROR, find_error(v->weighted, c->x)) : 0U,
    };
    if (sets == 0U) {
        return find_in_parts(v, c->x, places, kind.is_weighted ? 6U : 5U);
    }
    const PART above = ROWS(load)(v->above + c->x * PART_WORDS);
    const PART second = ROWS(load)(v->sets + places[2] + places[3]);
    if (kind.asks_little) {
        return ROWS(find)(ROWS(meet)(above, second));
    }
    const PART first = ROWS(load)(v->sets + places[0] + places[1]);
    const PART third = ROWS(load)(v->sets + places[4] + places[5]);
    return ROWS(find)(ROWS(meet)(ROWS(meet)(above, first), ROWS(meet)(second, third)));
}

/* Reads the sample at x, and moves on. All conditions are constants, so that each caller has a loop of its own. */
TARGET TIT_NUMBER_INLINE bool ROWS(read_step)(const row_view *v, row_cursor *c, uint32_t sets, row_kind kind) {
    const ptrdiff_t left = c->left;
    const ptrdiff_t over = v->up[c->x];
    const ptrdiff_t slope = left - c->up_left;
    const ptrdiff_t gradient = slope + over;
    const tit_leaf_answer leaf = v->answers[ROWS(find_leaf)(v, c, sets, kind)];
    const ptrdiff_t low = (left < over) ? left : over;
    const ptrdiff_t high = (left < over) ? over : left;
    const ptrdiff_t capped = (gradient > high) ? high : gradient;
    const ptrdiff_t down = over - c->up_left;
    int32_t guesses[GUESSES];
    guesses[TIT_PREDICT_ZERO] = 0;
    guesses[TIT_PREDICT_LEFT] = (int32_t)left;
    guesses[TIT_PREDICT_UP] = (int32_t)over;
    guesses[TIT_PREDICT_MEAN] = (int32_t)(left + over) / 2;
    guesses[TIT_PREDICT_SELECT] = (int32_t)((size_of(down) < size_of(slope)) ? left : over);
    guesses[TIT_PREDICT_GRADIENT] = (int32_t)((capped < low) ? low : capped);
    WEIGHTED_STEP step;
    if (kind.is_weighted) {
        const weighted_near near = near_of(v->weighted, c->x, v->row, v->up, v->up_up[c->x]);
        step = WEIGH(v->weighted, c->x, &near);
        guesses[TIT_PREDICT_WEIGHTED] = (step.mean + 3) >> TIT_WEIGHTED_BITS;
    }
    if (!kind.is_simple) {
        const int32_t up = (int32_t)over;
        const int32_t up_left = (int32_t)c->up_left;
        const int32_t right = (c->x + 1U < v->width) ? v->up[c->x + 1U] : up;
        const int32_t far = (c->x + 2U < v->width) ? v->up[c->x + 2U] : right;
        guesses[TIT_PREDICT_UPPER_RIGHT] = right;
        guesses[TIT_PREDICT_UPPER_LEFT] = up_left;
        guesses[TIT_PREDICT_LEFT_LEFT] = (int32_t)c->before;
        guesses[TIT_PREDICT_MEAN_LEFT_UPPER_LEFT] = ((int32_t)left + up_left) / 2;
        guesses[TIT_PREDICT_MEAN_UPPER_LEFT_UP] = (up_left + up) / 2;
        guesses[TIT_PREDICT_MEAN_UP_UPPER_RIGHT] = (up + right) / 2;
        guesses[TIT_PREDICT_WIDE] =
            (6 * up - 2 * v->up_up[c->x] + 7 * (int32_t)left + (int32_t)c->before + far + 3 * right + 8) / 16;
    }
    uint32_t value;
    if (kind.copies && v->symbols->copy_left > 0U) {
        value = tit_symbols_copy(v->symbols);
    } else if (tit_take_number(&v->codes, leaf.first, &c->state, &c->in, &value)) {
        if (kind.copies) {
            tit_symbols_put(v->symbols, value);
        }
    } else {
        tit_start_copy(v->symbols, value, &c->state, &c->in);
        value = tit_symbols_copy(v->symbols);
    }
    const int32_t sample = tit_wrap_add(guesses[leaf.predictor], tit_wrap_add(leaf.offset, tit_unpack_signed(value)));
    v->row[c->x] = sample;
    bool goes_on = (uint32_t)sample + (uint32_t)SAMPLE <= 2U * SAMPLE;
    if (kind.is_weighted && goes_on) {
        const int32_t error = step.mean - sample * 8;
        v->weighted->errors[0][c->x] = error;
        LEARN(v->weighted, c->x, &step, sample * 8);
        goes_on = size_of(error) <= LARGEST_ERROR; /* otherwise the next sums might overflow */
    } else if (kind.is_weighted) {
        int32_t far_guesses[TIT_GUESSES];
        memcpy(far_guesses, &step.guesses, sizeof far_guesses);
        learn_far(v->weighted, c->x, far_guesses, step.mean, sample);
    }
    c->x += 1U;
    c->before = left;
    c->left = sample;
    c->up_left = over;
    c->guess = gradient;
    return goes_on;
}

TARGET TIT_NUMBER_INLINE uint32_t ROWS(read_row)(const tit_set_reader *r, uint32_t y, int32_t *row, uint32_t sets,
                                                 row_kind kind) {
    const row_view v = open_view(r, y, row);
    row_cursor c = {.in = *r->in, .state = r->symbols->state};
    bool goes_on = true;
    if (kind.is_weighted) {
        c.x = EDGE;
        c.left = row[EDGE - 1];
        c.before = row[EDGE - 2];
        c.up_left = v.up[EDGE - 1];
        c.guess = c.before + c.up_left - v.up[EDGE - 2];
    } else {
        c.left = c.before = c.up_left = v.up[0];
        goes_on = ROWS(read_step)(&v, &c, sets, kind);
        c.before = c.left;
    }
    const size_t end = kind.is_weighted ? v.width - EDGE : v.width;
    while (goes_on && c.x < end) {
        goes_on = ROWS(read_step)(&v, &c, sets, kind);
    }
    *r->in = c.in;
    r->symbols->state = c.state;
    return (uint32_t)c.x;
}

TARGET TIT_NUMBER_INLINE void ROWS(judge_row)(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t sets) {
    if (sets == 0U) {
        if (r->earlier_count == 0U) {
            judge_parts(r, y, row, 0U);
        } else if (r->earlier_count == 1U) {
            judge_parts(r, y, row, 1U);
        } else {
            judge_parts(r, y, row, r->earlier_count);
        }
        return;
    }
    const bool has_columns = r->sets->columns != NULL;
    if (r->earlier_count == 0U && !has_columns) {
        ROWS(judge_above)(r, y, row, 0U, false);
    } else if (r->earlier_count == 1U) {
        ROWS(judge_above)(r, y, row, 1U, has_columns);
    } else {
        ROWS(judge_above)(r, y, row, r->earlier_count, has_columns);
    }
}

TARGET TIT_NUMBER_INLINE uint32_t ROWS(read_any)(tit_set_reader *r, uint32_t y, int32_t *row, uint32_t sets) {
    const bool is_simple = (r->predictors & ~(uint32_t)(SIMPLE | 1 << TIT_PREDICT_WEIGHTED)) == 0U;
    const bool copies = r->symbols->codes->copies;
    ROWS(judge_row)(r, y, row, sets);
    const bool is_short = is_simple && !copies;
    if (r->weighted != NULL) {
        return is_short ? ROWS(read_row)(r, y, row, sets, (row_kind){.is_weighted = true, .is_simple = true})
                        : ROWS(read_row)(r, y, row, sets, (row_kind){.is_weighted = true, .copies = true});
    }
    if (is_short && sets > 0U && !tit_sets_ask_left(r->sets)) {
        return ROWS(read_row)(r, y, row, sets, (row_kind){.is_simple = true, .asks_little = true});
    }
    return is_short ? ROWS(read_row)(r, y, row, sets, (row_kind){.is_simple = true})
                    : ROWS(read_row)(r, y, row, sets, (row_kind){.copies = true});
}
