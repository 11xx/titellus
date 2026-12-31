#include "slice.h"

#include <float.h>
#include <string.h>

#include "alpha.h"
#include "cells.h"
#include "dictionary.h"
#include "memory.h"
#include "slots.h"

enum {
    MOST_TRIES = 64, /* to find a glyph or a word in a table; what is not found is written twice */
    MOST_COLOURS = TIT_NARROW_PALETTE / 2, /* of the ground */
    ALPHA_SHIFT = 24,
};

bool tit_open_slice(tit_slice *s, bool (*cancelled)(void *context), void *context) {
    *s = (tit_slice){.heap = tit_heap_open(1U, TIT_HEAP_UNLIMITED)};
    s->pool = (s->heap != NULL) ? tit_pool_open(1U, 1U, s->heap) : NULL;
    if (s->pool == NULL) {
        return false;
    }
    tit_pool_watch(s->pool, cancelled, context);
    return true;
}

void tit_close_slice(tit_slice *s) { /* or one that was never opened */
    tit_pool_close(s->pool);
    tit_heap_close(s->heap);
}

/* Copies the regions that were found, or one that is all of the slice. */
static bool copy_regions(tit_slice *s, const tit_region *found, uint32_t count) {
    const tit_view *v = &s->page.view;
    size_t pixels = 0;
    for (uint32_t i = 0; i < count; ++i) {
        pixels += (size_t)found[i].width * found[i].height;
    }
    s->region_count = count;
    s->regions = tit_new((count + 1U) * sizeof *s->regions);
    uint32_t *cells = tit_new((pixels + 1U) * sizeof *cells);
    if (s->regions == NULL || cells == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const tit_region *r = &found[i];
        s->regions[i] = (tit_slice_region){.x = r->x,
                                           .y = r->y,
                                           .width = r->width,
                                           .height = r->height,
                                           .is_map = r->is_map,
                                           .spread = r->spread,
                                           .cells = cells};
        for (uint32_t y = r->y; y < r->y + r->height; ++y, cells += r->width) {
            tit_load_pixels(v, r->x, y, r->width, cells);
            for (uint32_t x = 0; x < r->width; ++x) {
                const uint32_t cell = tit_spread_pixel(cells[x]);
                cells[x] = v->is_swapped ? tit_swap_cell(cell) : cell;
            }
        }
    }
    return true;
}

static bool fill_with(tit_slice *s, const tit_region *all) {
    const uint32_t rows = s->page.view.height;
    s->use_count = 0;
    s->steps = tit_new(rows * sizeof *s->steps);
    s->ends = tit_new(rows * sizeof *s->ends);
    if (s->steps == NULL || s->ends == NULL || !tit_colours_open(&s->colours) ||
        tit_colours_add(&s->colours, TIT_REGION_BASE | s->page.view.ignored, rows) == UINT32_MAX) {
        return false;
    }
    for (uint32_t y = 0; y < rows; ++y) {
        s->steps[y] = (tit_step){.x = 0U, .colour = 0U};
        s->ends[y] = y + 1U;
    }
    return copy_regions(s, all, 1U);
}

static bool fill(tit_slice *s) {
    tit_region all = {.width = s->page.view.width, .height = s->page.view.height};
    return tit_sort_region(&all, &s->page.view) && fill_with(s, &all);
}

bool tit_fill_slice(tit_slice *s) {
    tit_heap_worker *former = tit_heap_enter(s->heap, 0U);
    const bool ok = fill(s);
    tit_heap_leave(former);
    return ok;
}

/* Puts the ground of all bands into one list with one set of colours. */
static bool join_lines(tit_slice *s) {
    const tit_page *p = &s->page;
    tit_lines *lines = tit_new_zeroed(p->band_count, sizeof *lines);
    s->ends = tit_new(p->view.height * sizeof *s->ends);
    bool ok = lines != NULL && s->ends != NULL && tit_colours_open(&s->colours);
    size_t count = 0;
    for (uint32_t b = 0; ok && b < p->band_count; ++b) {
        ok = tit_read_lines(&lines[b], &p->view, &p->bands[b], &p->words);
        count += lines[b].count;
    }
    s->steps = ok ? tit_new((count + 1U) * sizeof *s->steps) : NULL;
    ok = s->steps != NULL;
    uint32_t at = 0;
    for (uint32_t b = 0; ok && b < p->band_count; ++b) {
        const tit_lines *l = &lines[b];
        uint32_t *numbers = tit_new((l->colours.count + 1U) * sizeof *numbers);
        ok = numbers != NULL;
        for (uint32_t i = 0; ok && i < l->colours.count; ++i) {
            numbers[i] = tit_colours_add(&s->colours, l->colours.values[i], l->colours.uses[i]);
            ok = numbers[i] != UINT32_MAX;
        }
        for (uint32_t i = 0; ok && i < l->count; ++i) {
            s->steps[at + i] = (tit_step){.x = l->steps[i].x, .colour = numbers[l->steps[i].colour]};
        }
        for (uint32_t y = 0; y < p->bands[b].rows; ++y) {
            s->ends[p->bands[b].first + y] = at + l->ends[y];
        }
        at += l->count;
        tit_drop(numbers);
    }
    for (uint32_t b = 0; lines != NULL && b < p->band_count; ++b) {
        tit_free_lines(&lines[b]);
    }
    tit_drop(lines);
    return ok;
}

static bool read_alpha(tit_slice *s) {
    const tit_view *v = &s->page.view;
    s->alpha_ends = tit_new(v->height * sizeof *s->alpha_ends);
    size_t capacity = 0;
    uint32_t count = 0;
    for (uint32_t y = 0; s->alpha_ends != NULL && y < v->height; ++y) {
        tit_step *grown = tit_grow(s->alpha_steps, &capacity, (size_t)count + v->width, sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        s->alpha_steps = grown;
        const uint32_t more = tit_find_alpha_steps(v->pixels + y * v->stride, v->width, grown + count);
        s->is_clear = s->is_clear || more > 1U || grown[count].colour != UINT8_MAX;
        count += more;
        s->alpha_ends[y] = count;
    }
    return s->alpha_ends != NULL;
}

static bool are_alike(const tit_words *words, const tit_glyph *a, const tit_glyph *b) {
    const tit_word *of_a = &words->words[a->word];
    const tit_word *of_b = &words->words[b->word];
    return a->hash == b->hash && a->width == b->width && a->height == b->height &&
           tit_same_box(words->cells + of_a->cells + (size_t)a->top * of_a->width + a->x, of_a->width,
                        words->cells + of_b->cells + (size_t)b->top * of_b->width + b->x, of_b->width, a->width,
                        a->height);
}

/* A table of what is told apart by a hash, with one more than a number in each slot or 0. */
typedef struct table {
    uint32_t *slots;
    uint32_t shift;
    uint32_t mask;
} table;

static bool open_table(table *t, size_t entries) {
    t->shift = tit_slot_shift(entries * 2U);
    t->mask = (uint32_t)((UINT64_C(1) << (64U - t->shift)) - 1U);
    t->slots = tit_new_zeroed((size_t)t->mask + 1U, sizeof *t->slots);
    return t->slots != NULL;
}

/* Makes room for the signs of the glyphs that were found and of the cells of the grid. */
static bool reserve_signs(tit_slice *s) {
    const tit_page *p = &s->page;
    const tit_rhythm *r = &p->grid.rhythm;
    size_t signs = p->words.glyph_count + 1U;
    size_t kinds = signs;
    if (p->grid.is_taken) {
        signs += (size_t)p->grid.columns * r->lines;
        kinds += p->grid.cell_count;
    }
    s->kinds = tit_new(kinds * sizeof *s->kinds);
    s->kind_of = tit_new((p->words.glyph_count + 1U) * sizeof *s->kind_of);
    s->signs = tit_new(signs * sizeof *s->signs);
    s->patterns = tit_new(signs * sizeof *s->patterns);
    s->uses = tit_new(signs * sizeof *s->uses);
    return s->kinds != NULL && s->kind_of != NULL && s->signs != NULL && s->patterns != NULL && s->uses != NULL;
}

static bool is_same_pattern(const tit_slice *s, const tit_pattern *a, const tit_pattern *b) {
    bool same = a->count == b->count;
    for (uint32_t i = 0; same && i < a->count; ++i) {
        const tit_sign *x = &s->signs[a->first + i];
        const tit_sign *y = &s->signs[b->first + i];
        same = x->kind == y->kind && x->x == y->x && x->y == y->y;
    }
    return same;
}

/* Notes a word made of the signs from the first one on, which are dropped when another has the same. */
static void add_use(tit_slice *s, const table *t, uint32_t first, uint32_t x, uint32_t y) {
    const tit_pattern p = {.first = first, .count = s->sign_count - first};
    uint64_t key = 0;
    for (uint32_t i = first; i < s->sign_count; ++i) {
        const tit_sign *sign = &s->signs[i];
        key = (key ^ ((uint64_t)sign->kind << 32U | sign->x << 16U | sign->y)) * UINT64_C(0x9E3779B97F4A7C15);
        key ^= key >> 32U;
    }
    uint32_t at = tit_slot(key, t->shift);
    uint32_t tries = MOST_TRIES;
    while (t->slots[at] != 0U && tries > 0U && !is_same_pattern(s, &p, &s->patterns[t->slots[at] - 1U])) {
        at = (at + 1U) & t->mask;
        tries -= 1U;
    }
    if (t->slots[at] == 0U || tries == 0U) {
        s->patterns[s->pattern_count] = p;
        t->slots[at] = ++s->pattern_count;
    } else {
        s->sign_count = first;
    }
    s->uses[s->use_count++] = (tit_use){.pattern = t->slots[at] - 1U, .x = x, .y = y};
}

/* Tells the glyphs apart by their cells, and then the words by their glyphs. */
static bool sort_words(tit_slice *s, const table *patterns) {
    const tit_words *words = &s->page.words;
    table kinds;
    if (!open_table(&kinds, words->glyph_count)) {
        return false;
    }
    for (uint32_t i = 0; i < words->glyph_count;) {
        const uint32_t word = words->glyphs[i].word;
        const uint32_t first = s->sign_count;
        for (; i < words->glyph_count && words->glyphs[i].word == word; ++i) {
            const tit_glyph *g = &words->glyphs[i];
            uint32_t at = tit_slot(g->hash, kinds.shift);
            uint32_t tries = MOST_TRIES;
            while (kinds.slots[at] != 0U && tries > 0U && !are_alike(words, g, &s->kinds[kinds.slots[at] - 1U])) {
                at = (at + 1U) & kinds.mask;
                tries -= 1U;
            }
            if (kinds.slots[at] == 0U || tries == 0U) {
                s->kinds[s->kind_count] = *g;
                kinds.slots[at] = ++s->kind_count;
            }
            s->kind_of[i] = kinds.slots[at] - 1U;
            s->signs[s->sign_count++] = (tit_sign){.kind = s->kind_of[i], .x = g->x, .y = g->top};
        }
        add_use(s, patterns, first, words->words[word].x, words->words[word].y);
    }
    tit_drop(kinds.slots);
    return true;
}

/* The strips of the grid, whose words stand behind all others, get columns and glyphs as these have. */
static bool index_strips(tit_slice *s) {
    tit_words *words = &s->page.words;
    const uint32_t first = s->page.grid.first_word;
    size_t columns = 0;
    size_t more = 0;
    for (uint32_t i = 0; i < words->count; ++i) {
        const tit_word *w = &words->words[i];
        const bool has_columns = i < first && w->taken && w->region == 0U && w->tiles == 0U;
        columns = (has_columns && w->columns + (size_t)w->width > columns) ? w->columns + (size_t)w->width : columns;
        more += (i >= first) ? w->width : 0U;
    }
    tit_column *grown = tit_resize(words->columns, (columns + more + 1U) * sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    words->columns = grown;
    for (uint32_t i = first; i < words->count; ++i) {
        words->words[i].columns = (uint32_t)columns;
        columns += words->words[i].width;
    }
    size_t capacity = words->glyph_count + 1U;
    return tit_index_words(words, first, words->count, &capacity);
}

/* Each cell of the grid is a kind, and stretches of them are words. */
static void sort_cells(tit_slice *s, const table *patterns) {
    const tit_grid *g = &s->page.grid;
    const tit_rhythm *r = &g->rhythm;
    const uint32_t first_kind = s->kind_count;
    for (uint32_t i = 1; i < g->cell_count; ++i) {
        const tit_grid_cell *c = &g->cells[i];
        const bool is_used = c->strip != 0U; /* or else it stands in lines that are not taken alone */
        const tit_strip *strip = is_used ? &g->strips[c->strip - 1U] : NULL;
        s->kinds[s->kind_count++] = (tit_glyph){
            .hash = c->hash,
            .word = is_used ? g->first_word + c->strip - 1U : UINT32_MAX,
            .x = is_used ? c->start + c->left - strip->left : 0U,
            .width = (uint32_t)c->end - c->left,
            .top = is_used ? c->top - strip->top : 0U,
            .height = (uint32_t)c->bottom - c->top,
            .ink = c->ink,
        };
    }
    const uint64_t *numbers = g->numbers;
    for (uint32_t i = 0; i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t y = r->y + i / r->pane_count * r->cell_height;
        for (uint32_t c = 0; g->is_line_taken[i] != 0U && c < pane->columns; ++c) {
            const uint32_t first = s->sign_count;
            const uint32_t start = c;
            for (; c < pane->columns && numbers[c] != 0U; ++c) {
                const tit_grid_cell *cell = &g->cells[numbers[c]];
                s->signs[s->sign_count++] = (tit_sign){.kind = first_kind + (uint32_t)numbers[c] - 1U,
                                                       .x = (c - start) * r->cell_width + cell->left,
                                                       .y = cell->top};
            }
            if (c > start) {
                add_use(s, patterns, first, pane->x + start * r->cell_width, y);
            }
        }
        numbers += pane->columns;
    }
}

static bool list_first_glyphs(tit_slice *s) {
    const tit_words *words = &s->page.words;
    s->first_glyphs = tit_new((words->count + 1U) * sizeof *s->first_glyphs);
    for (uint32_t i = (uint32_t)words->glyph_count; s->first_glyphs != NULL && i-- > 0U;) {
        s->first_glyphs[words->glyphs[i].word] = i;
    }
    return s->first_glyphs != NULL;
}

/* Finds out which words and glyphs come more than once. */
static bool sort_signs(tit_slice *s) {
    table patterns;
    const tit_grid *g = &s->page.grid;
    const size_t cells = g->is_taken ? (size_t)g->columns * g->rhythm.lines : 0U;
    if (!reserve_signs(s) || !open_table(&patterns, s->page.words.glyph_count + cells) || !sort_words(s, &patterns)) {
        return false;
    }
    s->first_strip = UINT32_MAX - 1U;
    if (g->is_taken) {
        s->first_strip = g->first_word;
        if (!index_strips(s)) {
            return false;
        }
        sort_cells(s, &patterns);
    }
    tit_drop(patterns.slots);
    return list_first_glyphs(s);
}

static bool read(tit_slice *s) {
    tit_page *p = &s->page;
    bool is_photo = false;
    if (!tit_is_all_photo(&p->view, &is_photo)) {
        return false;
    }
    if (is_photo) {
        return fill_with(s, &(tit_region){.width = p->view.width, .height = p->view.height, .map_cost = FLT_MAX});
    }
    if (!tit_read_page(p, !s->is_clear)) {
        return false;
    }
    if (tit_page_is_filled(p)) {
        const float cost = p->regions.items[0].map_cost;
        return fill_with(s, &(tit_region){.width = p->view.width, .height = p->view.height, .map_cost = cost});
    }
    if (p->words.is_tangled || p->words.glyph_count >= UINT32_MAX / 2U) {
        return fill(s);
    }
    if (!sort_signs(s) || !join_lines(s)) {
        return false;
    }
    if (s->colours.count > MOST_COLOURS) {
        return fill(s);
    }
    return copy_regions(s, p->regions.items, p->regions.count);
}

bool tit_read_slice(tit_slice *s, const tit_view *view, uint32_t first, bool has_alpha) {
    tit_heap_reset(s->heap);
    *s = (tit_slice){.heap = s->heap, .pool = s->pool, .first = first};
    s->page.pool = s->pool;
    s->page.view = *view;
    s->page.is_translucent = has_alpha;
    s->page.view.ignored = UINT32_C(255) << ALPHA_SHIFT;
    tit_heap_worker *former = tit_heap_enter(s->heap, 0U);
    const bool ok = (!has_alpha || read_alpha(s)) && read(s);
    tit_heap_leave(former);
    return ok && !tit_pool_is_stopped(s->pool);
}
