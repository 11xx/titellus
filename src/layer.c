#include "layer.h"

#include <stdatomic.h>
#include <string.h>

#include "colours.h"
#include "memory.h"

/* The rows of a band with all that is to be written; colours are numbers, at first those of the band's own set. */
typedef struct lines {
    uint32_t *ends;
    tit_step *steps;
    size_t capacity;
    uint32_t count;
    tit_colours colours;
    uint32_t *ranks; /* of its colours in the palette */
} lines;

typedef struct layer {
    const tit_view *view;
    const tit_band *bands;
    const tit_words *words;
    lines *lines; /* one for each band */
    uint32_t band_count;
    uint32_t band_rows; /* of all bands but the last */
    uint32_t columns; /* of groups */
    tit_symbols *groups;
    tit_counts *counts;
    _Atomic bool failed;
} layer;

/* A row's steps, from the one that holds the first pixel of the group. */
typedef struct row_view {
    const tit_step *at;
    const tit_step *end;
} row_view;

/* Where the writer of a group stands. */
typedef struct group_writer {
    layer *l;
    tit_symbols *out;
    uint32_t x0;
    uint32_t width;
    uint32_t y0;
    uint32_t height;
    row_view *rows;
    uint64_t next; /* the pixel of the group behind the last one written */
} group_writer;

static bool put_step(lines *l, uint32_t x, uint32_t row_start, uint32_t colour) {
    const uint32_t number = tit_colours_add(&l->colours, colour, 1U);
    if (l->count == row_start || l->steps[l->count - 1U].colour != number) {
        l->steps[l->count++] = (tit_step){.x = x, .colour = number};
    }
    return number != UINT32_MAX;
}

/* Merges the steps of the ground with the pixels of the marks that no word has taken. */
static void merge_band(void *context, uint32_t worker, uint32_t index) {
    layer *all = context;
    (void)worker;
    const tit_band *band = &all->bands[index];
    lines *l = &all->lines[index];
    l->ends = tit_new(band->rows * sizeof *l->ends);
    bool ok = l->ends != NULL && tit_colours_open(&l->colours);
    for (uint32_t row = 0; ok && row < band->rows; ++row) {
        const uint32_t start = l->count;
        uint32_t step = tit_band_steps(band, row);
        const uint32_t steps_end = band->step_ends[row];
        tit_step *steps = tit_grow(l->steps, &l->capacity, (size_t)start + 2U * all->view->width + 2U, sizeof *steps);
        ok = steps != NULL;
        if (!ok) {
            break;
        }
        l->steps = steps;
        for (uint32_t m = tit_band_marks(band, row); m <= band->mark_ends[row]; ++m) {
            const bool last = m == band->mark_ends[row];
            const tit_mark *mark = last ? NULL : &band->marks[m];
            if (!last && all->words->words[mark->word].taken) {
                continue;
            }
            for (; step < steps_end && (last || band->steps[step].x < mark->x); ++step) {
                ok = ok && put_step(l, band->steps[step].x, start, band->steps[step].colour);
            }
            if (last) {
                break;
            }
            for (uint32_t x = mark->x; ok && x < mark->end; ++x) {
                ok = put_step(l, x, start, tit_view_pixel(all->view, x, band->first + row));
            }
            for (; step < steps_end && band->steps[step].x < mark->end; ++step) {
            }
            if (mark->end < all->view->width && (step == steps_end || band->steps[step].x > mark->end)) {
                ok = ok && put_step(l, mark->end, start, mark->base);
            }
        }
        l->ends[row] = l->count;
    }
    if (!ok) {
        atomic_store(&all->failed, true);
    }
}

/* Makes one palette of the bands' colours. */
static int16_t *settle_colours(layer *l, uint32_t channels, uint32_t *count) {
    tit_colours all = {0};
    uint32_t *rank = NULL;
    int16_t *palette = NULL;
    bool ok = tit_colours_open(&all);
    for (uint32_t b = 0; ok && b < l->band_count; ++b) {
        const tit_colours *own = &l->lines[b].colours;
        l->lines[b].ranks = tit_new((own->count + 1U) * sizeof *l->lines[b].ranks);
        ok = l->lines[b].ranks != NULL;
        for (uint32_t i = 0; ok && i < own->count; ++i) {
            l->lines[b].ranks[i] = tit_colours_add(&all, own->values[i], own->uses[i]);
            ok = l->lines[b].ranks[i] != UINT32_MAX;
        }
    }
    if (ok) {
        rank = tit_new((all.count + 1U) * sizeof *rank);
        palette = tit_new((size_t)all.count * channels * sizeof *palette);
        ok = rank != NULL && palette != NULL && tit_rank_colours(all.values, all.uses, all.count, 8U, rank);
    }
    if (ok) {
        for (uint32_t b = 0; b < l->band_count; ++b) {
            for (uint32_t i = 0; i < l->lines[b].colours.count; ++i) {
                l->lines[b].ranks[i] = rank[l->lines[b].ranks[i]];
            }
        }
        for (uint32_t i = 0; i < all.count; ++i) {
            for (uint32_t c = 0; c < channels; ++c) {
                const uint32_t from = (l->view->is_swapped && c < 3U) ? 2U - c : c;
                palette[(size_t)c * all.count + rank[i]] = (int16_t)(all.values[i] >> (8U * from) & 255U);
            }
        }
        *count = all.count;
    } else {
        tit_drop(palette);
        palette = NULL;
    }
    tit_drop(rank);
    tit_colours_close(&all);
    return palette;
}

static void number_steps(void *context, uint32_t worker, uint32_t index) {
    layer *all = context;
    (void)worker;
    lines *l = &all->lines[index];
    for (uint32_t i = 0; i < l->count; ++i) {
        l->steps[i].colour = l->ranks[l->steps[i].colour];
    }
}

static uint32_t colour_at(const row_view *row, uint32_t x) {
    const tit_step *low = row->at;
    const tit_step *high = row->end;
    while (high - low > 1) {
        const tit_step *middle = low + (high - low) / 2;
        if (middle->x <= x) {
            low = middle;
        } else {
            high = middle;
        }
    }
    return low->colour;
}

static uint32_t context_at(const group_writer *w, uint64_t pixel) {
    const uint32_t x = (uint32_t)(pixel % w->width);
    const uint32_t y = (uint32_t)(pixel / w->width);
    const uint32_t at = w->x0 + x;
    const uint32_t up = (y > 0U) ? colour_at(&w->rows[y - 1U], at) : (x > 0U) ? colour_at(&w->rows[y], at - 1U) : 0U;
    const uint32_t left = (x > 0U) ? colour_at(&w->rows[y], at - 1U) : up;
    const uint32_t up_left = (x > 0U && y > 0U) ? colour_at(&w->rows[y - 1U], at - 1U) : left;
    const uint32_t up_right = (x + 1U < w->width && y > 0U) ? colour_at(&w->rows[y - 1U], at + 1U) : up;
    return TIT_PALETTE_CONTEXTS + tit_pixel_kind(left, up, up_left, up_right, 0U);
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
static uint32_t select_guess(uint32_t left, uint32_t up, uint32_t up_left) {
    return (distance(up, up_left) < distance(left, up_left)) ? left : up;
}

static void write_row(group_writer *w, uint32_t y) {
    const row_view *here = &w->rows[y];
    const row_view *above = (y > 0U) ? &w->rows[y - 1U] : NULL;
    const uint32_t end = w->x0 + w->width;
    const tit_step *a = here->at;
    const tit_step *b = (above != NULL) ? above->at : NULL;
    uint32_t left = (above != NULL) ? b->colour : 0U;
    uint32_t up_left = left;
    uint32_t colour = a->colour;
    uint32_t up = left;
    for (uint32_t x = w->x0; x < end;) {
        const uint32_t guess = (above != NULL) ? select_guess(left, up, up_left) : left;
        if (colour != guess) {
            const uint64_t pixel = (uint64_t)y * w->width + (x - w->x0);
            pass_over(w, pixel);
            tit_push(w->out, context_at(w, pixel), tit_indexed_config,
                     tit_pack_signed((int32_t)colour - (int32_t)guess));
            w->next = pixel + 1U;
        }
        left = colour;
        up_left = up;
        const uint32_t next_a = (a + 1 < here->end) ? a[1].x : end;
        const uint32_t next_b = (above != NULL && b + 1 < above->end) ? b[1].x : end;
        /* Behind a step both neighbours have settled, so only the places where one of the rows changes matter. */
        x = (next_a < next_b) ? next_a : next_b;
        if (x == next_a && x < end) {
            a += 1;
            colour = a->colour;
        }
        if (x == next_b && x < end) {
            b += 1;
            up = b->colour;
        }
    }
}

static void find_rows(group_writer *w) {
    const layer *l = w->l;
    for (uint32_t y = 0; y < w->height; ++y) {
        const uint32_t band = (w->y0 + y) / l->band_rows;
        const uint32_t row = (w->y0 + y) % l->band_rows;
        const lines *from = &l->lines[band];
        const tit_step *at = from->steps + ((row > 0U) ? from->ends[row - 1U] : 0U);
        const tit_step *end = from->steps + from->ends[row];
        while (at + 1 < end && at[1].x <= w->x0) {
            at += 1;
        }
        const tit_step *last = at + 1;
        while (last < end && last->x < w->x0 + w->width) {
            last += 1;
        }
        w->rows[y] = (row_view){.at = at, .end = last};
    }
}

static void write_group(void *context, uint32_t worker, uint32_t index) {
    layer *l = context;
    (void)worker;
    const uint32_t x0 = index % l->columns * TIT_LAYER_GROUP;
    const uint32_t y0 = index / l->columns * TIT_LAYER_GROUP;
    row_view rows[TIT_LAYER_GROUP];
    group_writer w = {
        .l = l,
        .out = &l->groups[index],
        .x0 = x0,
        .width = (l->view->width - x0 < TIT_LAYER_GROUP) ? l->view->width - x0 : TIT_LAYER_GROUP,
        .y0 = y0,
        .height = (l->view->height - y0 < TIT_LAYER_GROUP) ? l->view->height - y0 : TIT_LAYER_GROUP,
        .rows = rows,
    };
    w.out->counts = &l->counts[index];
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
        atomic_store(&l->failed, true);
        return;
    }
    pass_over(&w, (uint64_t)w.width * w.height);
}

static void free_layer(layer *l, uint32_t groups) {
    for (uint32_t b = 0; l->lines != NULL && b < l->band_count; ++b) {
        tit_drop(l->lines[b].ends);
        tit_drop(l->lines[b].steps);
        tit_drop(l->lines[b].ranks);
        tit_colours_close(&l->lines[b].colours);
    }
    for (uint32_t i = 0; l->groups != NULL && i < groups; ++i) {
        tit_drop(l->groups[i].items);
    }
    tit_drop(l->lines);
    tit_drop(l->groups);
    tit_drop(l->counts);
}

bool tit_code_layer(tit_indexed_code *code, tit_pool *pool, const tit_view *view, const tit_band *bands,
                    uint32_t band_count, const tit_words *words, bool has_alpha) {
    static const uint32_t start = 0;
    static const uint8_t predictors[TIT_PIXEL_KINDS] = {
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    };
    layer l = {.view = view, .bands = bands, .words = words, .band_count = band_count, .band_rows = bands[0].rows};
    tit_indexed x = {
        .frame = {.kind = TIT_FRAME_PICTURE,
                  .width = view->width,
                  .height = view->height,
                  .group_dim = TIT_LAYER_GROUP,
                  .has_alpha = has_alpha},
        .predictors = predictors,
        .classes = 1U,
        .starts = &start,
        .channels = has_alpha ? 4U : 3U,
    };
    const uint32_t groups = tit_frame_group_count(&x.frame);
    l.columns = (view->width + TIT_LAYER_GROUP - 1U) / TIT_LAYER_GROUP;
    l.lines = tit_new_zeroed(band_count, sizeof *l.lines);
    l.groups = tit_new_zeroed(groups, sizeof *l.groups);
    l.counts = tit_new_zeroed(groups, sizeof *l.counts);
    int16_t *palette = NULL;
    bool ok = l.lines != NULL && l.groups != NULL && l.counts != NULL;
    if (ok) {
        tit_pool_run(pool, band_count, merge_band, &l);
        ok = !atomic_load(&l.failed);
    }
    if (ok) {
        palette = settle_colours(&l, x.channels, &x.colours);
        ok = palette != NULL;
    }
    if (ok && x.colours <= TIT_MAX_PALETTE) {
        tit_pool_run(pool, band_count, number_steps, &l);
        tit_pool_run(pool, groups, write_group, &l);
        for (uint32_t i = 1; i < groups; ++i) {
            tit_add_counts(l.counts, &l.counts[i], tit_indexed_contexts(1U));
        }
        x.palette = palette;
        x.groups = l.groups;
        x.counts = l.counts;
        ok = !atomic_load(&l.failed);
    }
    ok = ok && tit_code_indexed(code, pool, &x);
    tit_drop(palette);
    free_layer(&l, groups);
    return ok;
}
