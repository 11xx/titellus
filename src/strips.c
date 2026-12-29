#include "strips.h"

#include "deep.h"
#include "memory.h"
#include "slots.h"

/* Makes a strip of a new cell and those new ones behind it. Returns how many cells it takes. */
static uint32_t make_strip(tit_grid *g, const uint64_t *numbers, uint32_t columns, uint32_t x, uint32_t y,
                           tit_word *word) {
    const uint32_t width = g->rhythm.cell_width;
    const uint32_t most = TIT_MAX_PIECE_WIDTH / width;
    const uint32_t left = g->cells[numbers[0]].left;
    uint32_t top = g->rhythm.cell_height;
    uint32_t bottom = 0;
    uint32_t end = 0;
    uint32_t count = 0;
    const uint32_t base = g->cells[numbers[0]].base;
    while (count < columns && count < most && numbers[count] != 0U && g->cells[numbers[count]].strip == 0U &&
           g->cells[numbers[count]].base == base) {
        tit_grid_cell *cell = &g->cells[numbers[count]];
        cell->strip = g->strip_count + 1U;
        cell->start = count * width;
        top = (cell->top < top) ? cell->top : top;
        bottom = (cell->bottom > bottom) ? cell->bottom : bottom;
        end = count * width + cell->end;
        count += 1U;
    }
    g->strips[g->strip_count++] = (tit_strip){.left = left, .top = top};
    *word = (tit_word){.x = x + left, .y = y + top, .width = end - left, .height = bottom - top, .taken = true};
    return count;
}

/* Lists the strips as words, and returns how many pixels they have. */
static size_t list_strips(tit_grid *g, tit_words *words) {
    const tit_rhythm *r = &g->rhythm;
    const uint64_t *numbers = g->numbers;
    size_t pixels = 0;
    for (uint32_t i = 0; i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t y = r->y + i / r->pane_count * r->cell_height;
        for (uint32_t c = 0; g->is_line_taken[i] != 0U && c < pane->columns;) {
            if (numbers[c] == 0U || g->cells[numbers[c]].strip != 0U) {
                c += 1U;
                continue;
            }
            tit_word *word = &words->words[words->count++];
            const uint32_t taken = make_strip(g, numbers + c, pane->columns - c, pane->x + c * r->cell_width, y, word);
            word->cells = pixels;
            word->ink = g->cells[numbers[c]].base; /* until its cells are filled */
            pixels += (size_t)word->width * word->height;
            c += taken;
        }
        numbers += pane->columns;
    }
    return pixels;
}

bool tit_add_strips(tit_grid *g, tit_words *words) {
    if (!g->is_taken || words->is_tangled) {
        return true;
    }
    size_t before = 0;
    for (uint32_t i = 0; i < words->count; ++i) {
        const tit_word *w = &words->words[i];
        const size_t end = w->cells + (size_t)w->width * w->height;
        before = (w->taken && w->region == 0U && w->tiles == 0U && end > before) ? end : before;
    }
    tit_word *more = tit_resize(words->words, ((size_t)words->count + g->cell_count) * sizeof *more);
    g->strips = tit_new(g->cell_count * sizeof *g->strips);
    if (more == NULL || g->strips == NULL) {
        words->words = (more != NULL) ? more : words->words;
        return false;
    }
    words->words = more;
    g->first_word = words->count;
    const size_t pixels = list_strips(g, words);
    uint32_t *cells = tit_resize(words->cells, (before + pixels + TIT_CELLS_BEHIND) * sizeof *cells);
    if (cells == NULL) {
        return false;
    }
    words->cells = cells;
    for (uint32_t i = g->first_word; i < words->count; ++i) {
        tit_word *w = &words->words[i];
        const uint32_t base = tit_spread_pixel(w->ink);
        w->cells += before;
        for (uint32_t y = 0; y < w->height; ++y) {
            for (uint32_t x = 0; x < w->width; ++x) {
                const uint32_t pixel = tit_view_pixel(g->view, w->x + x, w->y + y);
                uint32_t *cell = &cells[w->cells + (size_t)y * w->width + x];
                *cell = tit_spread_difference(tit_spread_pixel(pixel), base);
                if (g->view->deep != NULL && !tit_deep_add_cell(g->view->deep, pixel, w->ink, cell)) {
                    return false;
                }
            }
        }
        w->ink = w->width * w->height;
    }
    return true;
}

/* A stretch of a strip that has a cut, by what tells it apart. */
typedef struct cut_slot {
    uint32_t strip; /* one more than its number, or 0 */
    uint32_t start;
    uint32_t cells;
    uint32_t cut;
} cut_slot;

typedef struct placer {
    const tit_grid *g;
    tit_matches *found;
    uint32_t first_piece;
    cut_slot *slots;
    uint32_t shift;
} placer;

/* Finds the cut that shows cells that follow each other in a strip, or adds it. */
static bool find_cut(placer *p, const uint64_t *numbers, uint32_t count, uint32_t *cut) {
    const tit_grid_cell *first = &p->g->cells[numbers[0]];
    const uint32_t mask = (uint32_t)(UINT64_C(1) << (64U - p->shift)) - 1U;
    uint32_t slot = tit_slot((uint64_t)first->strip << 32U | first->start << 16U | count, p->shift);
    for (; p->slots[slot].strip != 0U; slot = (slot + 1U) & mask) {
        const cut_slot *s = &p->slots[slot];
        if (s->strip == first->strip && s->start == first->start && s->cells == count) {
            *cut = s->cut;
            return true;
        }
    }
    tit_matches *found = p->found;
    tit_cut *cuts = tit_grow(found->cuts, &found->cut_capacity, found->cut_count + 1U, sizeof *cuts);
    if (cuts == NULL) {
        return false;
    }
    found->cuts = cuts;
    uint32_t top = p->g->rhythm.cell_height;
    uint32_t bottom = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const tit_grid_cell *cell = &p->g->cells[numbers[i]];
        top = (cell->top < top) ? cell->top : top;
        bottom = (cell->bottom > bottom) ? cell->bottom : bottom;
    }
    const tit_strip *strip = &p->g->strips[first->strip - 1U];
    const uint32_t end = (count - 1U) * p->g->rhythm.cell_width + p->g->cells[numbers[count - 1U]].end;
    *cut = found->cut_count++;
    cuts[*cut] = (tit_cut){
        .piece = p->first_piece + first->strip - 1U,
        .x = first->start + first->left - strip->left,
        .y = top - strip->top,
        .width = end - first->left,
        .height = bottom - top,
    };
    p->slots[slot] = (cut_slot){.strip = first->strip, .start = first->start, .cells = count, .cut = *cut};
    return true;
}

/* Puts the cells of a line in places, as many at once as follow each other in a strip. */
static bool place_line(placer *p, const uint64_t *numbers, const tit_pane *pane, uint32_t y) {
    const tit_grid *g = p->g;
    const uint32_t width = g->rhythm.cell_width;
    for (uint32_t c = 0; c < pane->columns;) {
        if (numbers[c] == 0U) {
            c += 1U;
            continue;
        }
        const tit_grid_cell *first = &g->cells[numbers[c]];
        uint32_t count = 1;
        while (c + count < pane->columns && numbers[c + count] != 0U &&
               g->cells[numbers[c + count]].strip == first->strip &&
               g->cells[numbers[c + count]].start == first->start + count * width) {
            count += 1U;
        }
        uint32_t cut = 0;
        tit_matches *found = p->found;
        tit_place *places = tit_grow(found->places, &found->place_capacity, found->place_count + 1U, sizeof *places);
        if (places == NULL) {
            return false;
        }
        found->places = places;
        if (!find_cut(p, numbers + c, count, &cut)) {
            return false;
        }
        const uint32_t top = found->cuts[cut].y + g->strips[first->strip - 1U].top;
        places[found->place_count++] = (tit_place){.cut = cut, .x = pane->x + c * width + first->left, .y = y + top};
        found->cuts[cut].uses += 1U;
        c += count;
    }
    return true;
}

bool tit_place_strips(const tit_grid *g, uint32_t first_piece, tit_matches *found) {
    if (g->strip_count == 0U) {
        return true;
    }
    const tit_rhythm *r = &g->rhythm;
    uint32_t inked = 0;
    for (uint32_t i = 1; i < g->cell_count; ++i) {
        inked += g->cells[i].uses;
    }
    placer p = {.g = g, .found = found, .first_piece = first_piece, .shift = tit_slot_shift((size_t)inked + 1U)};
    p.slots = tit_new_zeroed((size_t)1 << (64U - p.shift), sizeof *p.slots);
    bool ok = p.slots != NULL;
    const uint64_t *numbers = g->numbers;
    for (uint32_t i = 0; ok && i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        ok = g->is_line_taken[i] == 0U || place_line(&p, numbers, pane, r->y + i / r->pane_count * r->cell_height);
        numbers += pane->columns;
    }
    tit_drop(p.slots);
    return ok;
}
