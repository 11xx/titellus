#include "layer.h"

#include <stdatomic.h>

#include "colours.h"
#include "deep.h"
#include "memory.h"
#include "steps.h"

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
    _Atomic bool failed;
} layer;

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
static int32_t *settle_colours(layer *l, const tit_frame *frame, uint32_t *count) {
    tit_colours all = {0};
    uint32_t *rank = NULL;
    int32_t *palette = NULL;
    const uint32_t channels = tit_frame_channels(frame);
    const uint32_t kept = frame->is_grey ? 1U : 3U;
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
        ok = rank != NULL && palette != NULL &&
             tit_rank_colours(all.values, all.uses, all.count, 8U, l->view->is_swapped, rank);
    }
    if (ok) {
        for (uint32_t b = 0; b < l->band_count; ++b) {
            for (uint32_t i = 0; i < l->lines[b].colours.count; ++i) {
                l->lines[b].ranks[i] = rank[l->lines[b].ranks[i]];
            }
        }
        for (uint32_t i = 0; i < all.count; ++i) {
            int32_t samples[TIT_DEEP_CHANNELS];
            if (l->view->deep != NULL) {
                tit_deep_colour_samples(l->view->deep, all.values[i], samples);
            }
            for (uint32_t c = 0; l->view->deep == NULL && c < 3U; ++c) {
                const uint32_t from = l->view->is_swapped ? 2U - c : c;
                samples[c] = (int32_t)(all.values[i] >> (8U * from) & 255U);
            }
            for (uint32_t c = 0; c < kept; ++c) {
                palette[(size_t)c * all.count + rank[i]] = samples[c];
            }
            if (channels > kept) { /* alpha comes from the frame below */
                palette[(size_t)kept * all.count + rank[i]] = 0;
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

static void free_lines(const layer *l) {
    for (uint32_t b = 0; l->lines != NULL && b < l->band_count; ++b) {
        tit_drop(l->lines[b].ends);
        tit_drop(l->lines[b].steps);
        tit_drop(l->lines[b].ranks);
        tit_colours_close(&l->lines[b].colours);
    }
    tit_drop(l->lines);
}

bool tit_code_layer(tit_indexed_code *code, tit_pool *pool, const tit_view *view, const tit_band *bands,
                    uint32_t band_count, const tit_words *words, bool has_alpha) {
    layer l = {.view = view, .bands = bands, .words = words, .band_count = band_count};
    tit_stepped s = {
        .frame = {.kind = has_alpha ? TIT_FRAME_ON_ALPHA : TIT_FRAME_PICTURE,
                  .width = view->width,
                  .height = view->height,
                  .group_dim = TIT_STEPS_GROUP,
                  .has_alpha = has_alpha,
                  .is_grey = view->format->is_grey},
        .band_rows = bands[0].rows,
    };
    s.channels = tit_frame_channels(&s.frame);
    *code = (tit_indexed_code){0};
    l.lines = tit_new_zeroed(band_count, sizeof *l.lines);
    tit_step_rows *rows = tit_new(band_count * sizeof *rows);
    int32_t *palette = NULL;
    bool ok = l.lines != NULL && rows != NULL;
    if (ok) {
        tit_pool_run(pool, band_count, merge_band, &l);
        ok = !atomic_load(&l.failed);
    }
    if (ok) {
        palette = settle_colours(&l, &s.frame, &s.colours);
        ok = palette != NULL;
    }
    if (ok && s.colours <= TIT_MAX_PALETTE) {
        tit_pool_run(pool, band_count, number_steps, &l);
        for (uint32_t b = 0; b < band_count; ++b) {
            rows[b] = (tit_step_rows){.steps = l.lines[b].steps, .ends = l.lines[b].ends};
        }
        s.bands = rows;
        s.palette = palette;
        ok = tit_code_steps(code, pool, &s);
    }
    tit_drop(palette);
    tit_drop(rows);
    free_lines(&l);
    return ok;
}
