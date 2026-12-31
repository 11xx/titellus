/*
 * The loops of read_by_sets.c for one kind of vector. Before this is included, PART is the type of a part of a set, and
 * PART_WORDS its size, and ROWS(name) gives functions their own names. TARGET names the processor, and these are there:
 * ROWS(load), ROWS(store), ROWS(meet), and ROWS(find), which tells the only bit in all parts of a set.
 */

/* Puts together what the rows above and earlier channels allow. */
TARGET TIT_NUMBER_INLINE void ROWS(judge_above)(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t parts,
                                                uint32_t earlier, bool has_columns) {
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
    for (uint32_t x = 0; x < width; ++x, to += parts * PART_WORDS) {
        const int32_t v = up[x];
        const int32_t left = (x > 0U) ? up[x - 1U] : v;
        const int32_t right = (x < last) ? up[x + 1U] : v;
        size_t places[2 + TIT_SET_BEFORE] = {
            place_of(s, TIT_SET_UP, v) + place_of(s, TIT_SET_UPPER_SLOPE, v - up_up[x]),
            place_of(s, TIT_SET_UP_SLOPE, left - v) + place_of(s, TIT_SET_RIGHT_SLOPE, v - right),
        };
        for (uint32_t k = 0; k < earlier; ++k) {
            const int32_t before = (x > 0U) ? here[k][x - 1U] : 0;
            places[2U + k] = place_before(s, k, here[k][x], before, over[k][x], (x > 0U) ? over[k][x - 1U] : before);
        }
        if (has_columns) {
            column += (x > column->last) ? 1U : 0U;
        }
        for (uint32_t i = 0; i < parts; ++i) {
            const uint32_t at = i * PART_WORDS;
            PART set = ROWS(meet)(ROWS(load)(start + at), ROWS(load)(sets + places[0] + at));
            set = ROWS(meet)(set, ROWS(load)(sets + places[1] + at));
            for (uint32_t k = 0; k < earlier; ++k) {
                set = ROWS(meet)(set, ROWS(load)(sets + places[2U + k] + at));
            }
            if (has_columns) {
                set = ROWS(meet)(set, ROWS(load)(sets + column->place + at));
            }
            ROWS(store)(to + at, set);
        }
    }
}

/* Reads the sample at x, and moves on. All conditions are constants, so that each caller has a loop of its own. */
TARGET TIT_NUMBER_INLINE bool ROWS(read_step)(const row_view *v, row_cursor *c, uint32_t parts, row_kind kind) {
    const tit_leaf_sets *s = v->tables;
    const uint64_t *above = v->above + c->x * parts * PART_WORDS;
    const ptrdiff_t left = c->left;
    const ptrdiff_t over = v->up[c->x];
    const ptrdiff_t slope = left - c->up_left;
    const ptrdiff_t gradient = slope + over;
    const uint64_t *first =
        v->sets + place_of(s, TIT_SET_LEFT, left) + place_of(s, TIT_SET_OUTER_SLOPE, left - c->before);
    const uint64_t *second = v->sets + place_of(s, TIT_SET_GRADIENT, gradient) + place_of(s, TIT_SET_LEFT_SLOPE, slope);
    const uint64_t *third =
        v->sets + place_of(s, TIT_SET_LEFT_LESS_GUESS, left - c->guess) +
        (kind.is_weighted ? place_of(s, TIT_SET_WEIGHTED_ERROR, find_error(v->weighted, c->x)) : 0U);
    PART set[TIT_SET_MOST_WORDS / PART_WORDS];
    for (uint32_t i = 0; i < parts; ++i) {
        const uint32_t at = i * PART_WORDS;
        set[i] = ROWS(meet)(ROWS(meet)(ROWS(load)(above + at), ROWS(load)(first + at)),
                            ROWS(meet)(ROWS(load)(second + at), ROWS(load)(third + at)));
    }
    const tit_leaf_answer leaf = s->answers[ROWS(find)(set, parts)];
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
    weighted_step step = {{0}, 0};
    if (kind.is_weighted) {
        step = weigh(v->weighted, c->x, v->row, v->up, v->up_up[c->x]);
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
    const bool is_error_small = !kind.is_weighted || learn(v->weighted, c->x, &step, sample);
    c->x += 1U;
    c->before = left;
    c->left = sample;
    c->up_left = over;
    c->guess = gradient;
    return is_error_small && (uint32_t)sample + (uint32_t)SAMPLE <= 2U * SAMPLE;
}

TARGET TIT_NUMBER_INLINE uint32_t ROWS(read_row)(const tit_set_reader *r, uint32_t y, int32_t *row, uint32_t parts,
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
        goes_on = ROWS(read_step)(&v, &c, parts, kind);
        c.before = c.left;
    }
    const size_t end = kind.is_weighted ? v.width - EDGE : v.width;
    while (goes_on && c.x < end) {
        goes_on = ROWS(read_step)(&v, &c, parts, kind);
    }
    *r->in = c.in;
    r->symbols->state = c.state;
    return (uint32_t)c.x;
}

TARGET TIT_NUMBER_INLINE void ROWS(judge_row)(tit_set_reader *r, uint32_t y, const int32_t *row, uint32_t parts) {
    const bool has_columns = r->sets->columns != NULL;
    switch (r->sets->earlier) {
    case 0:
        if (has_columns) {
            ROWS(judge_above)(r, y, row, parts, 0U, true);
        } else {
            ROWS(judge_above)(r, y, row, parts, 0U, false);
        }
        break;
    case 1:
        ROWS(judge_above)(r, y, row, parts, 1U, has_columns);
        break;
    default:
        ROWS(judge_above)(r, y, row, parts, r->sets->earlier, has_columns);
        break;
    }
}

TARGET TIT_NUMBER_INLINE uint32_t ROWS(read_parts)(tit_set_reader *r, uint32_t y, int32_t *row, uint32_t parts) {
    const bool is_simple = (r->sets->predictors & ~(uint32_t)SIMPLE) == 0U;
    const bool copies = r->symbols->codes->copies;
    ROWS(judge_row)(r, y, row, parts);
    if (r->weighted != NULL) {
        return copies ? ROWS(read_row)(r, y, row, parts, (row_kind){.is_weighted = true, .copies = true})
                      : ROWS(read_row)(r, y, row, parts, (row_kind){.is_weighted = true});
    }
    return (is_simple && !copies) ? ROWS(read_row)(r, y, row, parts, (row_kind){.is_simple = true})
                                  : ROWS(read_row)(r, y, row, parts, (row_kind){.copies = true});
}
