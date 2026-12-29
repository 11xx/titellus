#include "steps.h"

#include <stdatomic.h>

#include "memory.h"

/* A row's steps, from the one that holds the first pixel of the group. */
typedef struct row_view {
    const tit_step *at;
    const tit_step *end;
} row_view;

typedef struct step_work {
    const tit_stepped *s;
    uint32_t columns; /* of groups */
    uint32_t count;
    tit_symbols *groups;
    uint32_t sums;
    tit_counts *counts; /* so many */
    _Atomic bool failed;
} step_work;

/* Where the writer of a group stands. */
typedef struct group_writer {
    const tit_stepped *s;
    tit_symbols *out;
    uint32_t x0;
    uint32_t width;
    uint32_t y0;
    uint32_t height;
    row_view *rows;
    uint64_t next; /* the pixel of the group behind the last one written */
    uint32_t y; /* the row that was looked at last, and the steps there and above */
    const tit_step *here;
    const tit_step *above;
} group_writer;

/* What stands around a pixel. */
typedef struct around {
    uint32_t left;
    uint32_t up;
    uint32_t up_left;
    uint32_t up_right;
} around;

static uint32_t context_of(const around *a) {
    return TIT_PALETTE_CONTEXTS + tit_pixel_kind(a->left, a->up, a->up_left, a->up_right, 0U);
}

/* The last step that is not behind a column, from one that is not. */
static const tit_step *step_at(const tit_step *from, const tit_step *end, uint32_t x) {
    while (from + 1 < end && from[1].x <= x) {
        from += 1;
    }
    return from;
}

/* What stands around a pixel, which may not lie before the last one asked for. */
static uint32_t context_at(group_writer *w, uint64_t pixel) {
    const uint32_t x = (uint32_t)(pixel % w->width);
    const uint32_t y = (uint32_t)(pixel / w->width);
    const uint32_t at = w->x0 + x;
    const uint32_t before = (x > 0U) ? at - 1U : at;
    if (w->y != y || w->here == NULL) {
        w->y = y;
        w->here = w->rows[y].at;
        w->above = w->rows[(y > 0U) ? y - 1U : 0U].at;
    }
    w->here = step_at(w->here, w->rows[y].end, before);
    if (y == 0U) {
        const uint32_t left = (x > 0U) ? w->here->colour : 0U;
        return context_of(&(around){.left = left, .up = left, .up_left = left, .up_right = left});
    }
    const tit_step *end = w->rows[y - 1U].end;
    w->above = step_at(w->above, end, before);
    const tit_step *up = step_at(w->above, end, at);
    around a = {.up = up->colour, .up_left = w->above->colour, .up_right = up->colour};
    a.left = (x > 0U) ? w->here->colour : a.up;
    if (x + 1U < w->width) {
        a.up_right = step_at(up, end, at + 1U)->colour;
    }
    return context_of(&a);
}

/* Writes that the guesses are right up to this pixel. */
static void pass_over(group_writer *w, uint64_t pixel) {
    if (w->next == pixel) {
        return;
    }
    tit_push(w->out, context_at(w, w->next), tit_indexed_config, 0U);
    w->next += 1U;
    if (pixel - w->next >= TIT_MIN_COPY) {
        tit_push_copy(w->out, context_at(w, w->next), tit_indexed_distances(1U), (uint32_t)(pixel - w->next),
                      TIT_COPY_LAST);
        w->next = pixel;
    }
    for (; w->next < pixel; ++w->next) {
        tit_push(w->out, context_at(w, w->next), tit_indexed_config, 0U);
    }
}

static uint32_t distance(uint32_t a, uint32_t b) {
    return (a > b) ? a - b : b - a;
}

/* The format's choice between left and up: the one nearer to left plus up less upper left. */
static uint32_t select_guess(const around *a) {
    return (distance(a->up, a->up_left) < distance(a->left, a->up_left)) ? a->left : a->up;
}

/* Left plus up less upper left, but not beyond the two. */
static uint32_t slope_guess(const around *a) {
    const uint32_t low = (a->left < a->up) ? a->left : a->up;
    const uint32_t high = (a->left < a->up) ? a->up : a->left;
    return (a->up_left >= high) ? low : (a->up_left <= low) ? high : low + high - a->up_left;
}

static void write_row(group_writer *w, uint32_t y) {
    const row_view *here = &w->rows[y];
    const row_view *above = (y > 0U) ? &w->rows[y - 1U] : NULL;
    const uint32_t end = w->x0 + w->width;
    const tit_step *h = here->at;
    const tit_step *b = (above != NULL) ? above->at : NULL;
    uint32_t next_h = 0;
    uint32_t next_b = end;
    uint32_t colour = h->colour;
    around a = {0};
    if (above != NULL) {
        a = (around){.left = b->colour, .up = b->colour, .up_left = b->colour};
    }
    for (uint32_t x = w->x0; x < end;) {
        next_h = (h + 1 < here->end) ? h[1].x : end;
        next_b = (above != NULL && b + 1 < above->end) ? b[1].x : end;
        if (above == NULL) {
            a.up = a.left;
            a.up_left = a.left;
        }
        const uint32_t guess = w->s->has_slopes ? slope_guess(&a) : select_guess(&a);
        if (colour != guess) {
            const uint64_t pixel = (uint64_t)y * w->width + (x - w->x0);
            a.up_right = (next_b == x + 1U && next_b < end) ? b[1].colour : a.up;
            pass_over(w, pixel);
            tit_push(w->out, context_of(&a), tit_indexed_config, tit_pack_signed((int32_t)colour - (int32_t)guess));
            w->next = pixel + 1U;
        }
        a.left = colour;
        a.up_left = a.up;
        /* Behind a step both neighbours have settled, so only the places where one of the rows changes matter. */
        x = (next_h < next_b) ? next_h : next_b;
        if (x == next_h && x < end) {
            h += 1;
            colour = h->colour;
        }
        if (x == next_b && x < end) {
            b += 1;
            a.up = b->colour;
        }
    }
}

/* The first step from here on that lies at this column or behind it. */
static const tit_step *step_from(const tit_step *at, const tit_step *end, uint32_t x) {
    enum { FEW = 32 }; /* steps that take as long one by one */
    while (end - at > FEW) {
        const tit_step *middle = at + (end - at) / 2;
        if (middle->x < x) {
            at = middle + 1;
        } else {
            end = middle;
        }
    }
    while (at < end && at->x < x) {
        at += 1;
    }
    return at;
}

static void find_rows(group_writer *w) {
    for (uint32_t y = 0; y < w->height; ++y) {
        const tit_step_rows *from = &w->s->bands[(w->y0 + y) / w->s->band_rows];
        const uint32_t row = (w->y0 + y) % w->s->band_rows;
        const tit_step *at = from->steps + ((row > 0U) ? from->ends[row - 1U] : 0U);
        const tit_step *end = from->steps + from->ends[row];
        at = step_from(at + 1, end, w->x0 + 1U) - 1; /* the row begins with one */
        w->rows[y] = (row_view){.at = at, .end = step_from(at + 1, end, w->x0 + w->width)};
    }
}

static void write_group(void *context, uint32_t worker, uint32_t index) {
    step_work *work = context;
    const tit_frame *f = &work->s->frame;
    const uint32_t x0 = index % work->columns * TIT_STEPS_GROUP;
    const uint32_t y0 = index / work->columns * TIT_STEPS_GROUP;
    row_view rows[TIT_STEPS_GROUP];
    group_writer w = {
        .s = work->s,
        .out = &work->groups[index],
        .x0 = x0,
        .width = (f->width - x0 < TIT_STEPS_GROUP) ? f->width - x0 : TIT_STEPS_GROUP,
        .y0 = y0,
        .height = (f->height - y0 < TIT_STEPS_GROUP) ? f->height - y0 : TIT_STEPS_GROUP,
        .rows = rows,
    };
    w.out->counts = &work->counts[tit_pool_sum_of(work->sums, work->count, worker, index)];
    find_rows(&w);
    bool ok = true;
    for (uint32_t y = 0; ok && y < w.height; ++y) {
        const size_t steps =
            (size_t)(rows[y].end - rows[y].at) + ((y > 0U) ? (size_t)(rows[y - 1U].end - rows[y - 1U].at) : 0U);
        ok = tit_symbols_reserve(w.out, (steps + 2U) * 4U);
        if (ok) {
            write_row(&w, y);
        }
    }
    if (!ok) {
        atomic_store(&work->failed, true);
        return;
    }
    pass_over(&w, (uint64_t)w.width * w.height);
}

bool tit_code_steps(tit_indexed_code *code, tit_pool *pool, const tit_stepped *stepped) {
    static const uint32_t start = 0;
    const uint32_t groups = tit_frame_group_count(&stepped->frame);
    const uint32_t sums = tit_pool_sums(pool, groups);
    uint8_t predictors[TIT_PIXEL_KINDS];
    step_work w = {
        .s = stepped,
        .columns = (stepped->frame.width + TIT_STEPS_GROUP - 1U) / TIT_STEPS_GROUP,
        .count = groups,
        .groups = tit_new_zeroed(groups, sizeof *w.groups),
        .sums = sums,
        .counts = tit_new_zeroed(sums, sizeof *w.counts),
    };
    memset(predictors, stepped->has_slopes ? TIT_PREDICT_GRADIENT : TIT_PREDICT_SELECT, sizeof predictors);
    bool ok = w.groups != NULL && w.counts != NULL;
    if (ok) {
        tit_pool_run(pool, groups, write_group, &w);
        for (uint32_t i = 1; i < sums; ++i) {
            tit_add_counts(w.counts, &w.counts[i], tit_indexed_contexts(1U));
        }
        const tit_indexed x = {
            .frame = stepped->frame,
            .palette = stepped->palette,
            .colours = stepped->colours,
            .channels = stepped->channels,
            .classes = 1U,
            .starts = &start,
            .predictors = predictors,
            .groups = w.groups,
            .counts = w.counts,
        };
        ok = !atomic_load(&w.failed) && tit_code_indexed(code, pool, &x);
    }
    for (uint32_t i = 0; w.groups != NULL && i < groups; ++i) {
        tit_drop(w.groups[i].items);
    }
    tit_drop(w.groups);
    tit_drop(w.counts);
    return ok;
}
