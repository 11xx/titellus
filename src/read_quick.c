#include "read_quick.h"

#include "cpu.h"
#include "read_cells.h"

enum {
    SLOPES = TIT_SLOPES,
    SLOPE_LIMITS = TIT_SLOPE_LIMITS,
    MOST_SPAN = 1 << 16, /* between the least and the largest limit of a sample */
    LEAST_SAMPLES = 256, /* that are worth making tables for */
    CANCEL_ROWS = 64,
    PREDICTOR_BITS = TIT_CELL_PREDICTOR_BITS,
    IS_COPY = 1 << 15,
    AHEAD = 32, /* columns that are judged at once where runs may leave most of them out */
};

#define ALWAYS_INLINE inline __attribute__((always_inline))

titellus_status tit_quick_pack(tit_guard *guard, tit_coding *coding) {
    const tit_codes *codes = &coding->codes;
    if (codes->prefix) {
        return TITELLUS_OK;
    }
    const uint32_t alphabet = 1U << codes->log_alphabet;
    const size_t count = (size_t)codes->count * alphabet;
    coding->quick_slots = tit_guard_alloc(guard, count, sizeof *coding->quick_slots);
    coding->quick_symbols = tit_guard_calloc(guard, count, sizeof *coding->quick_symbols);
    if (coding->quick_slots == NULL || coding->quick_symbols == NULL || !tit_guard_spend(guard, count)) {
        return tit_guard_status(guard);
    }
    for (size_t i = 0; i < count; ++i) {
        const tit_ans_slot slot = codes->slots[i];
        const size_t first = i - i % alphabet;
        coding->quick_slots[i] = slot.own | (uint32_t)slot.other << 8U | (uint32_t)slot.other_first << 16U;
        if (slot.own < TIT_ANS_SCALE >> codes->log_alphabet) {
            coding->quick_symbols[first + slot.other].freq = slot.other_freq;
        }
        if (slot.own > 0U) {
            coding->quick_symbols[i].freq = slot.own_freq;
        }
    }
    bool fits = true;
    for (size_t i = 0; i < count; ++i) {
        const tit_uint_config c = codes->configs[i / alphabet];
        const uint32_t token = (uint32_t)(i % alphabet);
        const uint32_t split = 1U << c.split;
        tit_quick_symbol *s = &coding->quick_symbols[i];
        s->least = token;
        if (codes->copies && token >= codes->first_length) {
            s->freq |= (uint16_t)IS_COPY;
        } else if (token >= split) {
            const uint32_t order = tit_token_order(c, token);
            if (order > 31U) {
                fits &= s->freq == 0U;
                continue;
            }
            const uint32_t extra = order - c.msb - c.lsb;
            const uint32_t top = 1U << c.msb | ((token >> c.lsb) & ((1U << c.msb) - 1U));
            s->least = top << extra << c.lsb | (token & ((1U << c.lsb) - 1U));
            s->extra = (uint8_t)extra;
            s->shift = c.lsb;
        }
    }
    if (!fits) { /* such numbers would spoil the reading, which is not looked for here */
        tit_guard_free(guard, coding->quick_slots);
        tit_guard_free(guard, coding->quick_symbols);
        coding->quick_slots = NULL;
        coding->quick_symbols = NULL;
    }
    return TITELLUS_OK;
}

/* Levels of the left sample, already multiplied by what they count for in the number of a cell. */
typedef struct level_table {
    uint16_t *of; /* for each value from least to most, which stand for those beyond them as well */
    int32_t least;
    int32_t most;
} level_table;

/* The cells of rows between two limits, where only so many limits of the left sample matter as fit into two looks. */
typedef struct row_cells {
    const uint64_t *of;
    int32_t left_limits[SLOPE_LIMITS];
    uint32_t left_size; /* cells for each level of the left sample; 0 when its levels stand in a table */
    uint32_t up_size;
} row_cells;

/* What reading a plane needs. */
typedef struct quick_plane {
    const tit_coding *coding;
    tit_cells cells;
    level_table left;
    int32_t slope_limits[SLOPES][SLOPE_LIMITS];
    uint64_t *few; /* room for the cells of a row_cells */
    uint16_t *above; /* for each column, the part of the number of a cell that the row above decides */
    tit_symbols *symbols;
    tit_in *in;
    uint32_t width;
} quick_plane;

static titellus_status fill_levels(tit_guard *guard, const tit_limit_list *limits, uint32_t size, level_table *t,
                                   bool *fits) {
    t->least = (limits->count > 0U) ? limits->of[0] : 0;
    const int64_t most = (limits->count > 0U) ? (int64_t)limits->of[limits->count - 1U] + 1 : 0;
    if (most - t->least >= MOST_SPAN || most > INT32_MAX) {
        *fits = false;
        return TITELLUS_OK;
    }
    t->most = (int32_t)most;
    const uint32_t span = (uint32_t)(most - t->least) + 1U;
    t->of = tit_guard_alloc(guard, span, sizeof *t->of);
    if (t->of == NULL || !tit_guard_spend(guard, span / 8U)) {
        return tit_guard_status(guard);
    }
    uint32_t level = 0;
    for (uint32_t i = 0; i < span; ++i) {
        t->of[i] = (uint16_t)(level * size);
        level += (level < limits->count && t->least + (int32_t)i == limits->of[level]) ? 1U : 0U;
    }
    return TITELLUS_OK;
}

static titellus_status open_plane(tit_guard *guard, quick_plane *q, const tit_read_tree *tree, bool *fits) {
    *fits = tit_cells_measure(tree, &q->cells);
    if (!*fits) {
        return TITELLUS_OK;
    }
    for (uint32_t a = 0; a < SLOPES; ++a) {
        for (uint32_t i = 0; i < SLOPE_LIMITS; ++i) {
            q->slope_limits[a][i] = (i < q->cells.limits[a].count) ? q->cells.limits[a].of[i] : INT32_MAX;
        }
    }
    titellus_status status =
        fill_levels(guard, &q->cells.limits[TIT_AXIS_LEFT], q->cells.sizes[TIT_AXIS_LEFT], &q->left, fits);
    if (status != TITELLUS_OK || !*fits) {
        return status;
    }
    q->above = tit_guard_calloc(guard, q->width, sizeof *q->above);
    q->few = tit_guard_calloc(guard,
                              (size_t)(q->cells.limits[TIT_AXIS_UP].count + 1U) * (SLOPE_LIMITS + 1U) * TIT_SLOPE_CELLS,
                              sizeof *q->few);
    return (q->above != NULL && q->few != NULL) ? tit_cells_fill(guard, tree, q->coding->codes.log_alphabet, &q->cells)
                                                : tit_guard_status(guard);
}

static void close_plane(tit_guard *guard, quick_plane *q) {
    tit_guard_free(guard, q->left.of);
    tit_guard_free(guard, q->above);
    tit_guard_free(guard, q->few);
    tit_guard_free(guard, q->cells.of);
}

static ALWAYS_INLINE uint32_t level_of(const level_table *t, int32_t v) {
    v = (v < t->least) ? t->least : v;
    v = (v > t->most) ? t->most : v;
    return t->of[(int64_t)v - t->least];
}

static ALWAYS_INLINE uint32_t slope_level(const int32_t *limits, int32_t slope) {
    return ((slope > limits[0]) ? 1U : 0U) + ((slope > limits[1]) ? 1U : 0U);
}

/* Differences may leave the range of their type in broken files, and then wrap around. */
static ALWAYS_INLINE int32_t add(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

static ALWAYS_INLINE int32_t subtract(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

static ALWAYS_INLINE int32_t gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    const int32_t between = subtract(add(left, up), up_left);
    const int32_t guess = (up_left <= low) ? high : between;
    return (up_left >= high) ? low : guess;
}

/* What the samples above say about a cell. */
static ALWAYS_INLINE uint16_t judge(const quick_plane *q, int32_t up_left, int32_t up, int32_t up_right) {
    return (uint16_t)(slope_level(q->slope_limits[1], subtract(up_left, up)) * 3U +
                      slope_level(q->slope_limits[2], subtract(up, up_right)) * 9U);
}

/* The same for columns from from up to but without to. up_size is what a level of the sample above counts for. */
static ALWAYS_INLINE void judge_above(const quick_plane *q, uint32_t up_size, const int32_t *up, uint32_t from,
                                      uint32_t to) {
    const tit_limit_list *limits = &q->cells.limits[TIT_AXIS_UP];
    const uint32_t last = q->width - 1U;
    uint16_t *above = q->above;
    uint32_t x = from;
    if (x == 0U) {
        above[0] = judge(q, up[0], up[0], up[(last > 0U) ? 1U : 0U]);
        x = 1U;
    }
    const uint32_t end = (to < last) ? to : last;
    const int32_t down[SLOPE_LIMITS] = {q->slope_limits[1][0], q->slope_limits[1][1]};
    const int32_t right[SLOPE_LIMITS] = {q->slope_limits[2][0], q->slope_limits[2][1]};
    for (; x < end; ++x) {
        const int32_t up_slope = subtract(up[x - 1U], up[x]);
        const int32_t right_slope = subtract(up[x], up[x + 1U]);
        const uint32_t up_level = ((up_slope > down[0]) ? 3U : 0U) + ((up_slope > down[1]) ? 3U : 0U);
        const uint32_t right_level = ((right_slope > right[0]) ? 9U : 0U) + ((right_slope > right[1]) ? 9U : 0U);
        above[x] = (uint16_t)(up_level + right_level);
    }
    if (x < to) {
        above[x] = judge(q, up[x - 1U], up[x], up[x]);
    }
    for (uint32_t i = 0; i < limits->count; ++i) {
        const int32_t limit = limits->of[i];
        const uint16_t size = (uint16_t)up_size;
        for (x = from; x < to; ++x) {
            above[x] = (uint16_t)(above[x] + ((up[x] > limit) ? size : 0U));
        }
    }
}

/* Left or up, whichever is nearer to the gradient. */
static ALWAYS_INLINE int32_t select_near(int32_t left, int32_t up, int32_t up_left) {
    const int64_t down = (int64_t)up - up_left;
    const int64_t across = (int64_t)left - up_left;
    return (((down < 0) ? -down : down) < ((across < 0) ? -across : across)) ? left : up;
}

/* The next number, whose code starts at first. False in front of a copy, whose token has been taken then. */
static ALWAYS_INLINE bool next_number(const tit_coding *coding, size_t first, uint32_t *state, tit_in *in,
                                      uint32_t *value) {
    const uint32_t slot_bits = TIT_ANS_LOG_SCALE - (uint32_t)coding->codes.log_alphabet;
    tit_in_fill(in);
    const uint32_t place = *state & (TIT_ANS_SCALE - 1U);
    const uint32_t number = place >> slot_bits;
    const uint32_t within = place & ((1U << slot_bits) - 1U);
    const uint32_t slot = coding->quick_slots[first + number];
    const bool is_own = within < (slot & UINT8_MAX);
    const uint32_t symbol = is_own ? number : (slot >> 8U & UINT8_MAX);
    const uint32_t offset = within + (is_own ? 0U : slot >> 16U);
    const tit_quick_symbol *s = &coding->quick_symbols[first + symbol];
    const uint32_t freq = s->freq;
    const uint32_t next = (freq & (IS_COPY - 1U)) * (*state >> TIT_ANS_LOG_SCALE) + offset;
    /* Both ways to go on are worked out before it is known which one is right. */
    const bool is_low = next < 1U << 16U;
    const uint32_t longer = next << 16U | (uint32_t)(in->bits & UINT16_MAX);
    const uint64_t later = in->bits >> 16U;
    *state = is_low ? longer : next;
    in->bits = is_low ? later : in->bits;
    in->count -= is_low ? 16U : 0U;
    const uint32_t extra = s->extra;
    *value = s->least + (uint32_t)((in->bits & ((UINT64_C(1) << extra) - 1U)) << s->shift);
    tit_in_drop(in, extra);
    return (freq & IS_COPY) == 0U;
}

/* The copy whose token was taken last. */
static ALWAYS_INLINE void start_copy(tit_symbols *symbols, uint32_t token, uint32_t *state, tit_in *in) {
    tit_in there = *in; /* so that in itself stays in registers */
    symbols->state = *state;
    tit_symbols_start_copy(symbols, token, &there);
    *state = symbols->state;
    *in = there;
}

/* In the first row, the left sample stands for those above. */
static ALWAYS_INLINE void judge_top(const quick_plane *q, uint32_t up_size, int32_t left, uint32_t x) {
    uint32_t level = 0;
    for (uint32_t i = 0; i < q->cells.limits[TIT_AXIS_UP].count; ++i) {
        level += (left > q->cells.limits[TIT_AXIS_UP].of[i]) ? 1U : 0U;
    }
    q->above[x] = (uint16_t)(level * up_size + judge(q, 0, 0, 0));
}

/* The columns of a row outside of which it equals the one before. */
typedef struct span {
    uint32_t from;
    uint32_t to;
} span;

/* Where the way through a row has come to. */
typedef struct cursor {
    tit_in in; /* a copy that nothing else points to stays in registers */
    uint32_t state;
    int32_t left;
    int32_t up_left;
} cursor;

static ALWAYS_INLINE cursor open_cursor(const quick_plane *q, int32_t left) {
    return (cursor){.in = *q->in, .state = q->symbols->state, .left = left, .up_left = left};
}

static ALWAYS_INLINE void close_cursor(const quick_plane *q, const cursor *c) {
    *q->in = c->in;
    q->symbols->state = c->state;
}

/* What the tree says about the next sample; above is what the row above decides. */
static ALWAYS_INLINE uint64_t find_leaf(const quick_plane *q, const row_cells *cells, const cursor *c, uint32_t above) {
    const uint32_t left = (cells->left_size > 0U) ? slope_level(cells->left_limits, c->left) * cells->left_size
                                                  : level_of(&q->left, c->left);
    return cells->of[left + above + slope_level(q->slope_limits[0], subtract(c->left, c->up_left))];
}

/*
 * What is added to a number, with its offset. guesses holds one for each predictor; that of 0 stays 0, and the nearer
 * neighbour is up to the caller.
 */
static ALWAYS_INLINE int32_t guess_by(int32_t *guesses, uint64_t leaf, const cursor *c, int32_t up) {
    guesses[TIT_PREDICT_LEFT] = c->left;
    guesses[TIT_PREDICT_UP] = up;
    guesses[TIT_PREDICT_GRADIENT] = gradient(c->left, up, c->up_left);
    return add(guesses[leaf & ((1U << PREDICTOR_BITS) - 1U)], (int32_t)(uint32_t)(leaf >> 32U));
}

static span read_top_row(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up) {
    int32_t guesses[1U << PREDICTOR_BITS] = {0};
    cursor c = open_cursor(q, 0);
    (void)up;
    for (uint32_t x = 0; x < q->width; ++x) {
        judge_top(q, cells->up_size, c.left, x);
        guesses[TIT_PREDICT_SELECT] = c.left;
        const uint64_t leaf = find_leaf(q, cells, &c, q->above[x]);
        uint32_t value = 0;
        if (q->symbols->copy_left == 0U) {
            if (next_number(q->coding, (uint32_t)leaf >> PREDICTOR_BITS, &c.state, &c.in, &value)) {
                tit_symbols_put(q->symbols, value);
            } else {
                start_copy(q->symbols, value, &c.state, &c.in);
            }
        }
        if (q->symbols->copy_left > 0U) {
            value = tit_symbols_copy(q->symbols);
        }
        c.left = c.up_left = row[x] = add(guess_by(guesses, leaf, &c, c.left), tit_unpack_signed(value));
    }
    close_cursor(q, &c);
    return (span){.from = 0U, .to = q->width};
}

/* Reads a row below others whose leaves differ. */
static ALWAYS_INLINE span read_row_mixed(const quick_plane *q, const row_cells *cells, int32_t *row,
                                         const int32_t *up) {
    int32_t guesses[1U << PREDICTOR_BITS] = {0};
    const uint32_t width = q->width;
    tit_symbols *symbols = q->symbols;
    uint32_t *window = symbols->window; /* or null; for such trees, all of it is written */
    const uint32_t mask = symbols->mask;
    cursor c = open_cursor(q, up[0]);
    judge_above(q, cells->up_size, up, 0U, width);
    for (uint32_t x = 0; x < width;) {
        if (symbols->copy_left == 0U) {
            uint32_t value;
            uint32_t given = symbols->given;
            bool is_number = true;
            for (; x < width; ++x) {
                const uint64_t leaf = find_leaf(q, cells, &c, q->above[x]);
                is_number = next_number(q->coding, (uint32_t)leaf >> PREDICTOR_BITS, &c.state, &c.in, &value);
                if (!is_number) {
                    break;
                }
                if (window != NULL) {
                    window[given++ & mask] = value;
                }
                c.left = row[x] = add(guess_by(guesses, leaf, &c, up[x]), tit_unpack_signed(value));
                c.up_left = up[x];
            }
            symbols->given = given;
            if (!is_number) {
                start_copy(symbols, value, &c.state, &c.in);
            }
        }
        for (; x < width && symbols->copy_left > 0U; ++x) {
            const uint64_t leaf = find_leaf(q, cells, &c, q->above[x]);
            const int32_t change = tit_unpack_signed(tit_symbols_copy(symbols));
            c.left = row[x] = add(guess_by(guesses, leaf, &c, up[x]), change);
            c.up_left = up[x];
        }
    }
    close_cursor(q, &c);
    return (span){.from = 0U, .to = width};
}

/* The same when all leaves predict alike, in a way that goes on as the row above does where changes are zero. */
static ALWAYS_INLINE span read_row_alike(const quick_plane *q, const row_cells *cells, int32_t *row,
                                         const int32_t *up) {
    const bool selects = q->cells.selects;
    const uint32_t width = q->width;
    tit_symbols *symbols = q->symbols;
    span changed = {.from = width, .to = 0};
    uint32_t judged = 0;
    cursor c = open_cursor(q, up[0]);
    for (uint32_t x = 0; x < width;) {
        if (symbols->copy_left > 0U && c.left == c.up_left) {
            const uint32_t zeros = tit_symbols_zeros(symbols, width - x);
            if (zeros > 0U) {
                memcpy(row + x, up + x, zeros * sizeof *row);
                tit_symbols_skip_zeros(symbols, zeros);
                x += zeros;
                c.left = c.up_left = up[x - 1U];
                continue;
            }
        }
        uint32_t value;
        if (symbols->copy_left == 0U) {
            if (x >= judged) {
                judged = (width - x > AHEAD) ? x + AHEAD : width;
                judge_above(q, cells->up_size, up, x, judged);
            }
            const uint64_t leaf = find_leaf(q, cells, &c, q->above[x]);
            if (next_number(q->coding, (uint32_t)leaf >> PREDICTOR_BITS, &c.state, &c.in, &value)) {
                tit_symbols_put(symbols, value);
            } else {
                start_copy(symbols, value, &c.state, &c.in);
                continue;
            }
        } else {
            value = tit_symbols_copy(symbols);
        }
        const int32_t guess = selects ? select_near(c.left, up[x], c.up_left) : gradient(c.left, up[x], c.up_left);
        c.left = row[x] = add(guess, tit_unpack_signed(value));
        c.up_left = up[x];
        changed.from = (changed.from == width) ? x : changed.from;
        x += 1U;
        changed.to = x;
    }
    close_cursor(q, &c);
    return changed;
}

/* What a stream says of the numbers to come when copies only repeat the last one. */
typedef struct number_run {
    uint32_t value; /* the last number */
    uint32_t left; /* how often it still comes */
} number_run;

/* Whether each copy goes back by one number, whatever the stream says. */
static bool has_only_runs(const quick_plane *q) {
    const tit_symbols *s = q->symbols;
    const tit_codes *c = s->codes;
    if (!q->cells.alike || s->given > 0U || s->width == 0U) {
        return false;
    }
    /* Of the distances told by rows and columns, the one with number 1 leads to the number before. */
    return !c->copies || (c->lone[c->distance_code] == 1 && c->configs[c->distance_code].split > 0U);
}

/* Goes on with value as long as the row above holds up, and tells the first column where that ends. */
static ALWAYS_INLINE uint32_t fill_below(int32_t *row, uint32_t x, uint32_t end, int32_t up, int32_t value) {
    enum { STEP = 8 };
    for (; x + STEP <= end; x += STEP) {
        uint32_t any = 0;
        for (uint32_t k = 0; k < STEP; ++k) {
            any |= (uint32_t)(row[x + k] ^ up);
        }
        if (any != 0U) {
            break;
        }
        for (uint32_t k = 0; k < STEP; ++k) {
            row[x + k] = value;
        }
    }
    for (; x < end && row[x] == up; ++x) {
        row[x] = value;
    }
    return x;
}

/* Reads the first row of such a plane, where the left sample stands for those above. */
static span begin_row(const quick_plane *q, const row_cells *cells, number_run *run, int32_t *row) {
    number_run r = *run;
    cursor c = open_cursor(q, 0);
    for (uint32_t x = 0; x < q->width;) {
        if (r.left > 0U && r.value == 0U) {
            const uint32_t end = (r.left < q->width - x) ? x + r.left : q->width;
            r.left -= end - x;
            for (; x < end; ++x) {
                row[x] = c.left;
            }
            continue;
        }
        if (r.left > 0U) {
            r.left -= 1U;
        } else {
            judge_top(q, cells->up_size, c.left, x);
            const uint64_t leaf = find_leaf(q, cells, &c, q->above[x]);
            uint32_t value;
            if (!next_number(q->coding, (uint32_t)leaf >> PREDICTOR_BITS, &c.state, &c.in, &value)) {
                start_copy(q->symbols, value, &c.state, &c.in);
                r.left = q->symbols->copy_left;
                continue;
            }
            r.value = value;
        }
        c.left = c.up_left = add(c.left, tit_unpack_signed(r.value));
        row[x] = c.left;
        x += 1U;
    }
    close_cursor(q, &c);
    *run = r;
    return (span){.from = 0U, .to = q->width};
}

/*
 * Turns a row into the next one where it stands, for planes with nothing but runs whose leaves predict alike. Only what
 * differs is visited, and the tree is asked only where a number is read.
 */
static ALWAYS_INLINE span edit_row(const quick_plane *q, const row_cells *cells, number_run *run, int32_t *row) {
    const tit_limit_list *limits = &q->cells.limits[TIT_AXIS_UP];
    const bool selects = q->cells.selects;
    const uint32_t width = q->width;
    span changed = {.from = width, .to = 0};
    number_run r = *run;
    cursor c = open_cursor(q, row[0]);
    for (uint32_t x = 0; x < width;) {
        if (r.left > 0U && r.value == 0U && (c.left == c.up_left || row[x] == c.up_left)) {
            const uint32_t end = (r.left < width - x) ? x + r.left : width;
            uint32_t next = end;
            if (c.left == c.up_left) { /* all of it goes on as the row above does */
                c.left = c.up_left = row[end - 1U];
            } else {
                next = fill_below(row, x, end, c.up_left, c.left);
                changed.from = (changed.from == width) ? x : changed.from;
                changed.to = next;
            }
            r.left -= next - x;
            x = next;
            continue;
        }
        const int32_t up = row[x];
        if (r.left > 0U) {
            r.left -= 1U;
        } else {
            uint32_t level = judge(q, c.up_left, up, (x + 1U < width) ? row[x + 1U] : up);
            for (uint32_t i = 0; i < limits->count; ++i) {
                level += (up > limits->of[i]) ? cells->up_size : 0U;
            }
            const uint64_t leaf = find_leaf(q, cells, &c, level);
            uint32_t value;
            if (!next_number(q->coding, (uint32_t)leaf >> PREDICTOR_BITS, &c.state, &c.in, &value)) {
                start_copy(q->symbols, value, &c.state, &c.in);
                r.left = q->symbols->copy_left;
                continue;
            }
            r.value = value;
        }
        const int32_t guess = selects ? select_near(c.left, up, c.up_left) : gradient(c.left, up, c.up_left);
        c.left = add(guess, tit_unpack_signed(r.value));
        c.up_left = up;
        if (c.left != up) {
            row[x] = c.left;
            changed.from = (changed.from == width) ? x : changed.from;
            changed.to = x + 1U;
        }
        x += 1U;
    }
    close_cursor(q, &c);
    *run = r;
    return (changed.to > 0U) ? changed : (span){0};
}

/* These are compiled twice, the second time for processors with better shifts. */
typedef span (*row_reader)(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up);
typedef span (*row_editor)(const quick_plane *q, const row_cells *cells, number_run *run, int32_t *row);

static span read_mixed_plainly(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up) {
    return read_row_mixed(q, cells, row, up);
}

static span read_alike_plainly(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up) {
    return read_row_alike(q, cells, row, up);
}

static span edit_plainly(const quick_plane *q, const row_cells *cells, number_run *run, int32_t *row) {
    return edit_row(q, cells, run, row);
}

#if TIT_X86
TIT_AVX2 static span edit_avx2(const quick_plane *q, const row_cells *cells, number_run *run, int32_t *row) {
    return edit_row(q, cells, run, row);
}

TIT_AVX2 static span read_mixed_avx2(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up) {
    return read_row_mixed(q, cells, row, up);
}

TIT_AVX2 static span read_alike_avx2(const quick_plane *q, const row_cells *cells, int32_t *row, const int32_t *up) {
    return read_row_alike(q, cells, row, up);
}

#endif

static row_reader find_reader(const quick_plane *q) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return q->cells.alike ? read_alike_avx2 : read_mixed_avx2;
    }
#endif
    return q->cells.alike ? read_alike_plainly : read_mixed_plainly;
}

/* How many rows from here on are copies of zeros all through, and thus equal the one above. */
static uint32_t skip_equal_rows(const quick_plane *q, uint32_t rows) {
    if (!q->cells.alike || q->symbols->copy_left < q->width) {
        return 0;
    }
    const uint64_t most = (uint64_t)rows * q->width;
    const uint32_t zeros = tit_symbols_zeros(q->symbols, (most > UINT32_MAX) ? UINT32_MAX : (uint32_t)most);
    const uint32_t equal = zeros / q->width;
    tit_symbols_skip_zeros(q->symbols, equal * q->width);
    return equal;
}

/* Whether passing a limit of the left sample changes nothing in some rows. */
static bool is_limit_idle(const quick_plane *q, const uint64_t *cells, uint32_t limit) {
    const uint32_t size = q->cells.sizes[TIT_AXIS_LEFT];
    const uint32_t step = q->cells.sizes[TIT_AXIS_UP];
    for (uint32_t up = 0; up <= q->cells.limits[TIT_AXIS_UP].count; ++up) {
        const uint64_t *at = cells + (size_t)up * step + (size_t)limit * size;
        if (memcmp(at, at + size, size * sizeof *at) != 0) {
            return false;
        }
    }
    return true;
}

/* Finds the cells for rows of a level. When they ask for one colour of the ground, two limits are left. */
static row_cells find_row_cells(const quick_plane *q, uint32_t level) {
    const uint32_t size = q->cells.sizes[TIT_AXIS_LEFT];
    const uint32_t step = q->cells.sizes[TIT_AXIS_UP];
    const uint64_t *all = q->cells.of + (size_t)level * q->cells.sizes[TIT_AXIS_ROW];
    row_cells r = {.of = all, .left_limits = {INT32_MAX, INT32_MAX}, .up_size = step};
    uint32_t levels[SLOPE_LIMITS + 1] = {0}; /* one of those that are alike */
    uint32_t count = 0;
    for (uint32_t i = 0; i < q->cells.limits[TIT_AXIS_LEFT].count; ++i) {
        if (is_limit_idle(q, all, i)) {
            continue;
        }
        if (count == SLOPE_LIMITS) {
            return r;
        }
        r.left_limits[count] = q->cells.limits[TIT_AXIS_LEFT].of[i];
        count += 1U;
        levels[count] = i + 1U;
    }
    for (uint32_t up = 0; up <= q->cells.limits[TIT_AXIS_UP].count; ++up) {
        for (uint32_t i = 0; i <= SLOPE_LIMITS; ++i) {
            const uint32_t from = levels[(i <= count) ? i : 0U];
            memcpy(q->few + ((size_t)up * (SLOPE_LIMITS + 1U) + i) * size,
                   all + (size_t)up * step + (size_t)from * size, size * sizeof *all);
        }
    }
    r.of = q->few;
    r.left_size = size;
    r.up_size = (SLOPE_LIMITS + 1U) * size;
    return r;
}

static titellus_status read_rows(tit_guard *guard, const quick_plane *q, const tit_plane *p, const tit_row_sink *sink) {
    const row_reader read = find_reader(q);
    row_cells cells = {0};
    int32_t *row = p->data;
    int32_t *up = NULL;
    uint32_t level = 0;
    uint32_t next_check = 0;
    for (uint32_t y = 0; y < p->height;) {
        if (y >= next_check) {
            next_check = y + CANCEL_ROWS;
            if (!tit_guard_spend(guard, 0U)) {
                return tit_guard_status(guard);
            }
        }
        const uint32_t equal = (up != NULL) ? skip_equal_rows(q, p->height - y) : 0U;
        for (uint32_t i = 0; i < equal; ++i, ++y) {
            if (sink != NULL) {
                sink->take(sink->context, y, up, 0U, 0U);
            } else {
                memcpy(row, up, p->width * sizeof *row);
                up = row;
                row += p->stride;
            }
        }
        if (equal > 0U) {
            continue;
        }
        const uint32_t last_level = level;
        while (level < q->cells.limits[TIT_AXIS_ROW].count && (int64_t)y > q->cells.limits[TIT_AXIS_ROW].of[level]) {
            level += 1U;
        }
        if (y == 0U || level != last_level) {
            cells = find_row_cells(q, level);
        }
        const span changed = (up == NULL) ? read_top_row(q, &cells, row, up) : read(q, &cells, row, up);
        if (tit_in_failed(q->in)) {
            return TITELLUS_DAMAGED;
        }
        if (sink != NULL) {
            sink->take(sink->context, y, row, changed.from, changed.to);
        }
        up = row;
        /* Rows that are handed on take turns in two places. */
        row = (sink == NULL || row == p->data) ? row + p->stride : p->data;
        y += 1U;
    }
    return TITELLUS_OK;
}

/* The same for planes with nothing but runs, whose rows are handed on: one row is kept, and edited. */
static titellus_status edit_rows(tit_guard *guard, const quick_plane *q, const tit_plane *p, const tit_row_sink *sink) {
#if TIT_X86
    const row_editor edit = tit_cpu_has_avx2() ? edit_avx2 : edit_plainly;
#else
    const row_editor edit = edit_plainly;
#endif
    const tit_limit_list *limits = &q->cells.limits[TIT_AXIS_ROW];
    row_cells cells = find_row_cells(q, 0U);
    number_run run = {0};
    uint32_t level = 0;
    for (uint32_t y = 0; y < p->height; ++y) {
        if (y % CANCEL_ROWS == 0U && !tit_guard_spend(guard, 0U)) {
            return tit_guard_status(guard);
        }
        if (y > 0U && run.value == 0U && run.left >= q->width) {
            run.left -= q->width;
            sink->take(sink->context, y, p->data, 0U, 0U);
            continue;
        }
        const uint32_t last_level = level;
        while (level < limits->count && (int64_t)y > limits->of[level]) {
            level += 1U;
        }
        if (level != last_level) {
            cells = find_row_cells(q, level);
        }
        const span changed = (y == 0U) ? begin_row(q, &cells, &run, p->data) : edit(q, &cells, &run, p->data);
        if (tit_in_failed(q->in)) {
            return TITELLUS_DAMAGED;
        }
        sink->take(sink->context, y, p->data, changed.from, changed.to);
    }
    return TITELLUS_OK;
}

/* Whether a tree asks for nothing but the column, and guesses the sample to the left. */
static bool are_columns(const tit_read_tree *tree) {
    enum { MOST_NODES = 31 }; /* so that the walks cost little */
    if (tree->earlier != 0U || tree->asked != 1U << TIT_COLUMN || tree->predictors != 1U << TIT_PREDICT_LEFT ||
        tree->count > MOST_NODES) {
        return false;
    }
    for (uint32_t i = 0; i < tree->count; ++i) {
        const tit_read_node *n = &tree->nodes[i];
        if (n->property == TIT_READ_LEAF && (n->value != 0 || n->multiplier != 1U)) {
            return false;
        }
    }
    return true;
}

/* Finds the leaf of a column, and the first column behind it that has another one. */
static const tit_read_node *leaf_of_column(const tit_read_tree *tree, uint32_t x, uint32_t *end) {
    const tit_read_node *n = tree->nodes;
    while (n->property != TIT_READ_LEAF) {
        const bool is_above = (int64_t)x > n->value;
        if (!is_above && (uint32_t)n->value < *end) {
            *end = (uint32_t)n->value + 1U;
        }
        n = &tree->nodes[n->next + (is_above ? 0U : 1U)];
    }
    return n;
}

/* Reads a single row with such a tree, as the palettes of large drawings have it. */
static titellus_status read_columns(const quick_plane *q, const tit_read_tree *tree, int32_t *row) {
    tit_symbols *s = q->symbols;
    cursor c = open_cursor(q, 0);
    for (uint32_t x = 0; x < q->width;) {
        uint32_t end = q->width;
        const size_t first = (size_t)leaf_of_column(tree, x, &end)->next << q->coding->codes.log_alphabet;
        for (; x < end; ++x) {
            uint32_t value;
            if (s->copy_left > 0U) {
                value = tit_symbols_copy(s);
            } else if (next_number(q->coding, first, &c.state, &c.in, &value)) {
                tit_symbols_put(s, value);
            } else {
                start_copy(s, value, &c.state, &c.in);
                value = tit_symbols_copy(s);
            }
            c.left = add(c.left, tit_unpack_signed(value));
            row[x] = c.left;
        }
    }
    close_cursor(q, &c);
    return tit_in_failed(q->in) ? TITELLUS_DAMAGED : TITELLUS_OK;
}

titellus_status tit_quick_read(tit_guard *guard, tit_in *in, const tit_plane *plane, const tit_coding *coding,
                               const tit_read_tree *tree, tit_symbols *symbols, const tit_row_sink *sink, bool *done) {
    quick_plane q = {.coding = coding, .symbols = symbols, .in = in, .width = plane->width};
    *done = false;
    if (coding->quick_slots == NULL || (uint64_t)plane->width * plane->height < LEAST_SAMPLES) {
        return TITELLUS_OK;
    }
    if (plane->height == 1U && sink == NULL && are_columns(tree)) {
        *done = true;
        return read_columns(&q, tree, plane->data);
    }
    bool fits;
    titellus_status status = open_plane(guard, &q, tree, &fits);
    if (status == TITELLUS_OK && fits) {
        status =
            (sink != NULL && has_only_runs(&q)) ? edit_rows(guard, &q, plane, sink) : read_rows(guard, &q, plane, sink);
        *done = true;
    }
    close_plane(guard, &q);
    return status;
}
