#include "leaf.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "leaf_index.h"
#include "memory.h"
#include "sheet.h"
#include "steps.h"

enum {
    MANY_PLACES = 1 << 23, /* of patches, with which a leaf is full; readers take twice as many */
    STEP_WEIGHT = 32, /* bytes that writing takes at its height for each step of the ground, about */
    STEPS_AT_ONCE = 1 << 16,
    ALPHAS = 256,
    CHANNELS = 4,
};

/* Appends rows of steps, whose colours are looked up in numbers unless that is null. */
static bool take_steps(tit_step **steps, tit_room *step_room, uint32_t **ends, tit_room *end_room, const tit_step *more,
                       const uint32_t *more_ends, uint32_t rows, const uint32_t *numbers) {
    const uint32_t count = more_ends[rows - 1U];
    const uint32_t before = (uint32_t)step_room->count;
    tit_step *to = tit_extend(*steps, step_room, count, sizeof *to);
    *steps = (to != NULL) ? to : *steps;
    uint32_t *to_ends = tit_extend(*ends, end_room, rows, sizeof *to_ends);
    *ends = (to_ends != NULL) ? to_ends : *ends;
    if (to == NULL || to_ends == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        to[before + i] = more[i];
        to[before + i].colour = (numbers != NULL) ? numbers[more[i].colour] : more[i].colour;
    }
    for (uint32_t y = 0; y < rows; ++y) {
        to_ends[end_room->count++] = before + more_ends[y];
    }
    step_room->count += count;
    return true;
}

static bool take_ground(tit_leaf *l, const tit_slice *s) {
    uint32_t *numbers = tit_new((s->colours.count + 1U) * sizeof *numbers);
    bool ok = numbers != NULL;
    tit_heap_worker *former = tit_heap_enter(l->lasting, 0U);
    for (uint32_t i = 0; ok && i < s->colours.count; ++i) {
        numbers[i] = tit_colours_add(&l->colours, s->colours.values[i], s->colours.uses[i]);
        ok = numbers[i] != UINT32_MAX;
    }
    tit_heap_leave(former);
    const uint32_t rows = s->page.view.height;
    ok = ok && take_steps(&l->steps, &l->step_room, &l->ends, &l->end_room, s->steps, s->ends, rows, numbers);
    l->weight += (size_t)s->ends[rows - 1U] * STEP_WEIGHT;
    if (ok && s->alpha_steps != NULL) {
        ok = take_steps(&l->alpha_steps, &l->alpha_step_room, &l->alpha_ends, &l->alpha_end_room, s->alpha_steps,
                        s->alpha_ends, rows, NULL);
        l->weight += (size_t)s->alpha_ends[rows - 1U] * STEP_WEIGHT;
        l->is_clear = l->is_clear || s->is_clear;
    }
    return ok;
}

tit_leaf_result tit_leaf_add(tit_leaf *l, tit_slice *slice) {
    const bool is_heavy = l->weight >= l->most && (l->rows >= l->least_rows || l->weight / 2U >= l->most);
    if (l->rows > 0U && (is_heavy || l->place_room.count > MANY_PLACES ||
                         l->colours.count + slice->colours.count > TIT_NARROW_PALETTE)) {
        return TIT_LEAF_IS_FULL;
    }
    if (l->rows == 0U) {
        l->first = slice->first;
        l->view = slice->page.view;
        l->view.pixels = NULL;
    }
    tit_heap_worker *former = tit_heap_enter(l->heap, 0U);
    bool fits = true;
    bool ok = tit_take_letters(l, slice, &fits);
    if (ok && !fits) {
        ok = tit_fill_slice(slice);
    }
    ok = ok && tit_take_regions(l, slice) && take_ground(l, slice);
    tit_heap_leave(former);
    if (tit_pool_is_stopped(l->pool) || tit_pool_is_stopped(slice->pool)) {
        return TIT_LEAF_STOPPED;
    }
    if (!ok) {
        return TIT_LEAF_FAILED;
    }
    l->rows += slice->page.view.height;
    tit_heap_reset(l->heap);
    return TIT_LEAF_TOOK;
}

static bool open_colours(tit_leaf *l) {
    tit_heap_worker *former = tit_heap_enter(l->lasting, 0U);
    const bool ok = tit_colours_open(&l->colours);
    tit_heap_leave(former);
    return ok;
}

/* Gives back what grew. */
static void free_arrays(tit_leaf *l) {
    free(l->steps);
    free(l->ends);
    free(l->alpha_steps);
    free(l->alpha_ends);
    free(l->words.words);
    free(l->words.cells);
    free(l->words.columns);
    free(l->words.glyphs);
    free(l->glyph_ends);
    free(l->letters);
    free(l->matches.pieces);
    free(l->matches.cuts);
    free(l->matches.places);
    free(l->slots);
    free(l->atoms);
    free(l->known);
    free(l->known_slots);
    tit_free_index(l);
}

/* The arrays stay for the next slices, which need about as much. Giving them back would leave holes in memory. */
bool tit_empty_leaf(tit_leaf *l) {
    tit_room *const rooms[] = {
        &l->step_room, &l->end_room,    &l->alpha_step_room, &l->alpha_end_room, &l->word_room,
        &l->cell_room, &l->column_room, &l->glyph_room,      &l->glyph_end_room, &l->letter_room,
        &l->atom_room, &l->known_room,  &l->piece_room,      &l->cut_room,       &l->place_room,
    };
    for (size_t i = 0; i < sizeof rooms / sizeof *rooms; ++i) {
        rooms[i]->count = 0;
    }
    if (l->known_slots != NULL) {
        memset(l->known_slots, 0, l->known_slot_count * sizeof *l->known_slots);
    }
    if (l->slots != NULL) {
        memset(l->slots, 0, l->slot_count * sizeof *l->slots);
    }
    tit_forget_index(l);
    l->words.count = 0;
    l->matches.map_area = 0;
    l->weight = 0;
    l->rows = 0;
    l->is_clear = false;
    tit_heap_reset(l->heap);
    tit_heap_reset(l->lasting);
    l->colours = (tit_colours){0};
    return open_colours(l);
}

tit_leaf *tit_open_leaf(size_t most, uint32_t least_rows, bool (*cancelled)(void *context), void *context) {
    tit_leaf *l = calloc(1, sizeof *l);
    if (l == NULL) {
        return NULL;
    }
    l->most = most;
    l->least_rows = least_rows;
    l->heap = tit_heap_open(1U, TIT_HEAP_UNLIMITED);
    l->lasting = tit_heap_open(1U, TIT_HEAP_UNLIMITED);
    l->pool = (l->heap != NULL) ? tit_pool_open(1U, 1U, l->heap) : NULL;
    if (l->lasting == NULL || l->pool == NULL || !open_colours(l)) {
        tit_close_leaf(l);
        return NULL;
    }
    tit_pool_watch(l->pool, cancelled, context);
    return l;
}

void tit_close_leaf(tit_leaf *l) {
    if (l != NULL) {
        free_arrays(l);
        tit_pool_close(l->pool);
        tit_heap_close(l->heap);
        tit_heap_close(l->lasting);
        free(l);
    }
}

bool tit_leaf_is_clear(const tit_leaf *l) {
    return l->is_clear;
}

uint32_t tit_leaf_rows(const tit_leaf *l) {
    return l->rows;
}

enum {
    SHEETS_JOB,
    GROUND_JOB,
    ALPHA_JOB,
    JOBS,
};

/* The work of writing a leaf. */
typedef struct leaf_work {
    tit_leaf *leaf;
    tit_pool *pool;
    const tit_leaf_place *place;
    tit_file sheets;
    tit_bits patches;
    tit_indexed_code ground;
    tit_indexed_code alpha;
    _Atomic bool failed;
} leaf_work;

typedef struct numbering {
    tit_step *steps;
    size_t count;
    const uint32_t *numbers;
} numbering;

static void number_steps(void *context, uint32_t worker, uint32_t index) {
    const numbering *n = context;
    (void)worker;
    const size_t first = (size_t)index * STEPS_AT_ONCE;
    const size_t end = (n->count - first < STEPS_AT_ONCE) ? n->count : first + STEPS_AT_ONCE;
    for (size_t i = first; i < end; ++i) {
        n->steps[i].colour = n->numbers[n->steps[i].colour];
    }
}

static tit_frame frame_of(const leaf_work *w, tit_frame_kind kind) {
    return (tit_frame){
        .kind = kind,
        .width = w->leaf->view.width,
        .height = w->leaf->rows,
        .group_dim = TIT_STEPS_GROUP,
        .has_alpha = w->place->has_alpha,
        .is_part = w->place->is_part,
        .goes_on = w->place->goes_on,
        .top = w->leaf->first,
    };
}

static bool code_ground(leaf_work *w) {
    tit_leaf *l = w->leaf;
    const bool has_alpha = w->place->has_alpha;
    uint32_t *rank = tit_new((l->colours.count + 1U) * sizeof *rank);
    int32_t *palette = (rank != NULL) ? tit_lay_out_colours(&l->colours, &l->view, has_alpha ? 4U : 3U, rank) : NULL;
    bool ok = palette != NULL;
    if (ok) {
        numbering n = {.steps = l->steps, .count = l->step_room.count, .numbers = rank};
        tit_pool_run(w->pool, (uint32_t)((n.count + STEPS_AT_ONCE - 1U) / STEPS_AT_ONCE), number_steps, &n);
        const tit_step_rows rows = {.steps = l->steps, .ends = l->ends};
        const tit_stepped stepped = {
            .frame = frame_of(w, has_alpha ? TIT_FRAME_ON_ALPHA : TIT_FRAME_PICTURE),
            .bands = &rows,
            .band_rows = l->rows,
            .palette = palette,
            .colours = l->colours.count,
            .channels = has_alpha ? 4U : 3U,
        };
        ok = tit_code_steps(&w->ground, w->pool, &stepped);
    }
    tit_drop(palette);
    tit_drop(rank);
    return ok;
}

/* Alpha has all values that occur in a palette, in their order, on black. */
static bool code_alpha(leaf_work *w) {
    const tit_leaf *l = w->leaf;
    bool used[ALPHAS] = {false};
    uint32_t places[ALPHAS] = {0};
    int32_t palette[CHANNELS * ALPHAS] = {0};
    uint32_t count = 0;
    for (size_t i = 0; i < l->alpha_step_room.count; ++i) {
        used[l->alpha_steps[i].colour] = true;
    }
    for (uint32_t v = 0; v < ALPHAS; ++v) {
        places[v] = count;
        count += used[v] ? 1U : 0U;
    }
    for (uint32_t v = 0; v < ALPHAS; ++v) {
        if (used[v]) {
            palette[(CHANNELS - 1U) * count + places[v]] = (int32_t)v;
        }
    }
    numbering n = {.steps = l->alpha_steps, .count = l->alpha_step_room.count, .numbers = places};
    tit_pool_run(w->pool, (uint32_t)((n.count + STEPS_AT_ONCE - 1U) / STEPS_AT_ONCE), number_steps, &n);
    const tit_step_rows rows = {.steps = l->alpha_steps, .ends = l->alpha_ends};
    const tit_stepped stepped = {
        .frame = frame_of(w, TIT_FRAME_ALPHA),
        .bands = &rows,
        .band_rows = l->rows,
        .palette = palette,
        .colours = count,
        .channels = CHANNELS,
        .has_slopes = true,
    };
    return tit_code_steps(&w->alpha, w->pool, &stepped);
}

static bool code_sheets(leaf_work *w) {
    tit_leaf *l = w->leaf;
    l->words.view = &l->view;
    l->matches.piece_count = (uint32_t)l->piece_room.count;
    l->matches.cut_count = (uint32_t)l->cut_room.count;
    l->matches.place_count = (uint32_t)l->place_room.count;
    return l->matches.place_count == 0U ||
           tit_add_sheets(&w->sheets, &w->patches, w->pool, &l->words, &l->matches, NULL, w->place->has_alpha);
}

static void do_job(void *context, uint32_t worker, uint32_t index) {
    leaf_work *w = context;
    (void)worker;
    const bool ok = (index == SHEETS_JOB)   ? code_sheets(w)
                    : (index == GROUND_JOB) ? code_ground(w)
                                            : !w->place->has_alpha || code_alpha(w);
    if (!ok) {
        atomic_store(&w->failed, true);
    }
}

bool tit_code_leaf(tit_leaf *leaf, tit_pool *pool, const tit_leaf_place *place, tit_file *file) {
    leaf_work w = {.leaf = leaf, .pool = pool, .place = place};
    tit_pool_run(pool, JOBS, do_job, &w);
    const bool ok = !atomic_load(&w.failed) && !w.sheets.is_refused && w.ground.fits;
    *file = w.sheets;
    file->is_wide = file->is_wide || w.ground.is_wide;
    return ok && (!place->has_alpha || tit_add_indexed(file, &w.alpha, NULL)) &&
           tit_add_indexed(file, &w.ground, (leaf->place_room.count > 0U) ? &w.patches : NULL);
}
