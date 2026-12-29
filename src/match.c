#include "match.h"

#include <stdatomic.h>
#include <string.h>

#include "dictionary.h"
#include "memory.h"
#include "slots.h"
#include "strips.h"

struct tit_matcher {
    tit_dictionary d;
    tit_matches *found;
    uint32_t *homes; /* for each such column the one of a piece that holds the same, counted through all words */
    uint32_t *piece_of; /* for each column of a word that is in a piece, that piece */
    uint32_t *sheet_columns; /* the columns of all pieces, one piece behind the other */
    tit_chains sheet; /* of these columns */
    uint32_t *cut_heads; /* chains of the cuts, one more than their numbers */
    uint32_t cut_shift;
    uint32_t *cut_next;
    size_t cut_next_capacity;
    tit_segment *atoms; /* of the word at hand; their sources are columns of pieces */
    size_t atom_capacity;
    uint32_t atom_count;
    const tit_grid *grid;
    uint32_t strip_pieces; /* the first of the pieces that are strips of the grid, behind those that are glyphs */
    uint32_t region_pieces; /* the first of the pieces that are regions, behind all others */
    _Atomic bool failed;
};

static uint64_t cut_key(uint32_t source, uint32_t width) {
    return (uint64_t)source << 32U | width;
}

/* The cut that shows these columns of a piece, or TIT_NONE. */
static uint32_t find_cut(const tit_matcher *m, uint32_t source, uint32_t width) {
    const tit_matches *found = m->found;
    for (uint32_t i = m->cut_heads[tit_slot(cut_key(source, width), m->cut_shift)]; i != 0U; i = m->cut_next[i - 1U]) {
        const tit_cut *cut = &found->cuts[i - 1U];
        const tit_piece *piece = &found->pieces[cut->piece];
        if (cut->width == width && m->d.words->words[piece->word].columns + piece->x + cut->x == source) {
            return i - 1U;
        }
    }
    return TIT_NONE;
}

static uint32_t add_cut(tit_matcher *m, tit_cut cut) {
    tit_matches *found = m->found;
    tit_cut *cuts = tit_grow(found->cuts, &found->cut_capacity, found->cut_count + 1U, sizeof *cuts);
    if (cuts == NULL) {
        return TIT_NONE;
    }
    found->cuts = cuts;
    uint32_t *next = tit_grow(m->cut_next, &m->cut_next_capacity, found->cut_count + 1U, sizeof *next);
    if (next == NULL) {
        return TIT_NONE;
    }
    m->cut_next = next;
    cuts[found->cut_count] = cut;
    return found->cut_count++;
}

static bool add_place(tit_matcher *m, tit_place place) {
    tit_matches *found = m->found;
    tit_place *places = tit_grow(found->places, &found->place_capacity, found->place_count + 1U, sizeof *places);
    if (places == NULL) {
        return false;
    }
    found->places = places;
    found->cuts[place.cut].uses += 1U;
    places[found->place_count++] = place;
    return true;
}

/* Puts columns of a piece where the word has the same ones. */
static bool use_columns(tit_matcher *m, const tit_word *w, const tit_segment *s, uint32_t cut) {
    uint32_t top = 0;
    uint32_t end = 0;
    if (cut == TIT_NONE) {
        tit_find_column_rows(m->d.words->columns + s->source, s->width, &top, &end);
        const uint32_t piece = m->piece_of[s->source];
        const tit_piece *p = &m->found->pieces[piece];
        cut = add_cut(m, (tit_cut){
                             .piece = piece,
                             .x = s->source - (m->d.words->words[p->word].columns + p->x),
                             .y = top - p->y,
                             .width = s->width,
                             .height = end - top,
                         });
        if (cut == TIT_NONE) {
            return false;
        }
        uint32_t *head = &m->cut_heads[tit_slot(cut_key(s->source, s->width), m->cut_shift)];
        m->cut_next[cut] = *head;
        *head = cut + 1U;
    }
    tit_find_column_rows(m->d.words->columns + w->columns + s->x, s->width, &top, &end);
    return add_place(m, (tit_place){.cut = cut, .x = w->x + s->x, .y = w->y + top});
}

static bool add_piece(tit_matcher *m, tit_piece piece) {
    tit_matches *found = m->found;
    tit_piece *pieces = tit_grow(found->pieces, &found->piece_capacity, found->piece_count + 1U, sizeof *pieces);
    if (pieces == NULL) {
        return false;
    }
    found->pieces = pieces;
    pieces[found->piece_count++] = piece;
    return true;
}

static bool add_atom(tit_matcher *m, tit_segment s) {
    tit_segment *grown = tit_grow(m->atoms, &m->atom_capacity, m->atom_count + 1U, sizeof *grown);
    if (grown == NULL) {
        return false;
    }
    m->atoms = grown;
    grown[m->atom_count++] = s;
    return true;
}

/* Lists the columns of pieces that hold what a stretch of the dictionary does. */
static bool add_atoms(tit_matcher *m, const tit_word *w, const tit_segment *s) {
    const tit_column *own = m->d.words->columns + w->columns + s->x;
    const tit_column *columns = m->d.words->columns;
    const uint32_t *homes = m->homes + s->source;
    for (uint32_t x = 0; x < s->width;) {
        const uint32_t piece = m->piece_of[homes[x]];
        uint32_t end = x + 1U;
        while (end < s->width && homes[end] == homes[x] + (end - x) && m->piece_of[homes[end]] == piece &&
               own[end].top - own[x].top == columns[homes[end]].top - columns[homes[x]].top) {
            end += 1U;
        }
        if (!add_atom(m, (tit_segment){.x = s->x + x, .width = end - x, .source = homes[x]})) {
            return false;
        }
        x = end;
    }
    return true;
}

/* Whether a piece has two atoms of a word just as the word does, with nothing between them. */
static bool goes_on(const tit_matcher *m, const tit_word *w, const tit_segment *a, const tit_segment *b) {
    const tit_column *columns = m->d.words->columns;
    const tit_column *own = columns + w->columns;
    if (b->source != a->source + (b->x - a->x) || m->piece_of[b->source] != m->piece_of[a->source] ||
        (uint32_t)columns[b->source].top - columns[a->source].top != (uint32_t)own[b->x].top - own[a->x].top) {
        return false;
    }
    for (uint32_t x = a->x + a->width; x < b->x; ++x) {
        if (columns[a->source + (x - a->x)].end != 0U || own[x].end != 0U) {
            return false;
        }
    }
    return true;
}

/* Puts the atoms of a word in their places, several at once where a piece has them together and it pays. */
static bool place_atoms(tit_matcher *m, const tit_word *w) {
    for (uint32_t i = 0; i < m->atom_count;) {
        tit_segment s = m->atoms[i];
        uint32_t cut = find_cut(m, s.source, s.width);
        uint32_t cost = (cut != TIT_NONE) ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
        uint32_t end = i + 1U;
        for (uint32_t k = i + 1U; k < m->atom_count && goes_on(m, w, &m->atoms[k - 1U], &m->atoms[k]); ++k) {
            const tit_segment *a = &m->atoms[k];
            const tit_segment both = {.x = s.x, .width = a->x + a->width - s.x, .source = s.source};
            const uint32_t cut_of_both = find_cut(m, both.source, both.width);
            cost += (find_cut(m, a->source, a->width) != TIT_NONE) ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
            if (cut_of_both != TIT_NONE || cost > TIT_NEW_CUT_BITS) {
                cost = (cut_of_both != TIT_NONE) ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
                cut = cut_of_both;
                s = both;
                end = k + 1U;
            }
        }
        if (!use_columns(m, w, &s, cut)) {
            return false;
        }
        i = end;
    }
    m->atom_count = 0;
    return true;
}

/* Puts new columns of a word on the sheet. */
static bool place_new(tit_matcher *m, const tit_word *w, const tit_segment *s) {
    const uint32_t first = w->columns + s->x;
    uint32_t top = 0;
    uint32_t end = 0;
    tit_find_column_rows(m->d.words->columns + first, s->width, &top, &end);
    for (uint32_t i = 0; i < s->width; ++i) {
        m->piece_of[first + i] = m->found->piece_count;
    }
    const tit_piece piece = {
        .word = (uint32_t)(w - m->d.words->words),
        .x = s->x,
        .y = top,
        .width = s->width,
        .height = end - top,
    };
    return add_piece(m, piece);
}

/* Notes for the new glyphs of a word where their columns are to be found. */
static void settle_homes(tit_matcher *m, const tit_word *w, const tit_segment *s, uint32_t *glyph,
                         uint32_t glyphs_end) {
    const uint32_t end = s->x + s->width;
    for (uint32_t i = *glyph; i < glyphs_end && m->d.words->glyphs[i].x < end; ++i) {
        const tit_glyph *g = &m->d.words->glyphs[i];
        if (g->x + g->width <= s->x) {
            *glyph = i + 1U;
            continue;
        }
        if (!tit_is_new_glyph(&m->d, i)) {
            continue;
        }
        const uint32_t start = m->d.entries[m->d.entry_of[i]].start;
        const uint32_t from = (s->x > g->x) ? s->x : g->x;
        const uint32_t to = (end < g->x + g->width) ? end : g->x + g->width;
        for (uint32_t x = from; x < to; ++x) {
            m->homes[start + x - g->x] = (s->source == TIT_NONE) ? w->columns + x : m->homes[s->source + x - s->x];
        }
    }
}

/* Puts the new columns of a batch's words on the sheet, in the order of the words. */
static bool place_segments(tit_matcher *m, const tit_batch *b) {
    const tit_words *words = m->d.words;
    uint32_t next = 0;
    for (uint32_t i = b->first; i < b->end && next < b->count;) {
        const uint32_t word = b->segments[next].word;
        while (words->glyphs[i].word != word) {
            i += 1U;
        }
        uint32_t end = i;
        while (end < b->end && words->glyphs[end].word == word) {
            end += 1U;
        }
        const tit_word *w = &words->words[word];
        for (uint32_t glyph = i; next < b->count && b->segments[next].word == word; ++next) {
            const tit_segment *s = &b->segments[next];
            if (s->source == TIT_NONE && !place_new(m, w, s)) {
                return false;
            }
            settle_homes(m, w, s, &glyph, end);
        }
        i = end;
    }
    return true;
}

/* Links the places on the sheet where probably the same few columns begin. */
static bool link_sheet(tit_matcher *m) {
    const tit_matches *found = m->found;
    size_t count = 0;
    for (uint32_t i = 0; i < m->strip_pieces; ++i) {
        count += found->pieces[i].width;
    }
    m->sheet_columns = tit_new((count + 1U) * sizeof *m->sheet_columns);
    if (m->sheet_columns == NULL || !tit_open_chains(&m->sheet, count)) {
        return false;
    }
    for (uint32_t i = 0; i < m->strip_pieces; ++i) {
        const tit_piece *p = &found->pieces[i];
        const uint32_t first = m->d.words->words[p->word].columns + p->x;
        for (uint32_t x = 0; x < p->width; ++x) {
            m->sheet_columns[m->sheet.count + x] = first + x;
        }
        tit_add_columns(&m->sheet, m->d.words->columns + first, p->width);
    }
    return true;
}

/* How many columns from one of a piece on are like those of a glyph. More than some are compared cell by cell too. */
static uint32_t match_sheet(const tit_matcher *m, const tit_word *w, uint32_t x, uint32_t limit, uint32_t column,
                            uint32_t longest) {
    const tit_piece *p = &m->found->pieces[m->piece_of[column]];
    const tit_word *from = &m->d.words->words[p->word];
    const uint32_t left = from->columns + p->x + p->width - column;
    const tit_column *own = m->d.words->columns + w->columns + x;
    if (left <= longest) {
        return 0U;
    }
    const uint32_t length = tit_match_length(own, m->d.words->columns + column, (left < limit) ? left : limit);
    const tit_columns_view view = {
        .columns = m->d.words->columns + column,
        .cells = m->d.words->cells + from->cells + (column - from->columns),
        .stride = from->width,
    };
    return (length > 0U && tit_same_part(m->d.words, w, x, &view, length)) ? length : 0U;
}

/* The longest stretch on the sheet that begins like the columns of a glyph from here on, if longer than one known. */
static uint32_t find_on_sheet(const tit_matcher *m, const tit_word *w, uint32_t x, uint32_t limit, uint32_t longest,
                              uint32_t *source) {
    const tit_chains *c = &m->sheet;
    const tit_column *own = m->d.words->columns + w->columns + x;
    const tit_reach_keys keys = tit_find_keys(own, limit);
    for (uint32_t r = 0; r < TIT_REACHES && (r == TIT_FAR || longest < TIT_LONG); ++r) {
        uint32_t next = keys.has[r] ? c->heads[r][tit_slot(keys.of[r], c->shift)] : 0U;
        for (uint32_t tries = (r == TIT_FAR) ? TIT_LONG_TRIES : TIT_TRIES; next != 0U && longest < limit && tries > 0U;
             --tries) {
            const uint32_t at = next - 1U;
            next = c->before[r][at];
            if (at + longest >= c->count || c->hashes[at + longest] != own[longest].hash) {
                continue; /* it cannot be longer */
            }
            const uint32_t length = match_sheet(m, w, x, limit, m->sheet_columns[at], longest);
            if (length > longest) {
                longest = length;
                *source = m->sheet_columns[at];
            }
        }
    }
    return longest;
}

/* Where the columns end that one piece holds from the home of a column of a new glyph on, side by side as here. */
static uint32_t end_of_run(const tit_matcher *m, const uint32_t *homes, const tit_column *own, uint32_t x,
                           uint32_t width) {
    const tit_column *columns = m->d.words->columns;
    const uint32_t piece = m->piece_of[homes[x]];
    const uint16_t top = columns[homes[x]].top;
    uint32_t end = x + 1U;
    while (end < width && homes[end] == homes[x] + (end - x) && m->piece_of[homes[end]] == piece &&
           own[end].top - own[x].top == columns[homes[end]].top - top) {
        end += 1U;
    }
    return end;
}

/* Covers a new glyph with fewer places where it can, now that all pieces are known. steps has room for its columns. */
static void improve_entry(tit_matcher *m, uint32_t index, tit_step_back *steps) {
    const tit_entry *e = &m->d.entries[index];
    const tit_glyph *g = &m->d.words->glyphs[e->glyph];
    const tit_word *w = &m->d.words->words[g->word];
    const tit_column *own = m->d.words->columns + w->columns + g->x;
    uint32_t *homes = m->homes + e->start;
    for (uint32_t x = 1; x <= g->width; ++x) {
        steps[x].cost = UINT32_MAX;
    }
    steps[0].cost = 0;
    uint32_t covered = 0;
    uint32_t run_end = 0;
    for (uint32_t x = 0; x < g->width; ++x) {
        const bool in_run = x < run_end; /* what the home offers from here on, it has offered from an earlier column */
        run_end = in_run ? run_end : end_of_run(m, homes, own, x, g->width);
        const uint32_t at_home = run_end - x;
        uint32_t length = at_home;
        uint32_t source = homes[x];
        if (x + TIT_QUAD <= g->width && x >= covered && source != w->columns + g->x + x) {
            length = find_on_sheet(m, w, g->x + x, g->width - x, length, &source);
            covered = (length > 4U * TIT_QUAD) ? x + length - 2U * TIT_QUAD : 0U;
        }
        for (uint32_t i = (in_run && length == at_home) ? length + 1U : 1U; i <= length; ++i) {
            tit_offer(&steps[x + i], steps[x].cost + 1U, x, source);
        }
    }
    for (uint32_t end = g->width; end > 0U; end = steps[end].from) {
        for (uint32_t x = steps[end].from; x < end; ++x) {
            homes[x] = steps[end].source + (x - steps[end].from);
        }
    }
}

static void improve_batch(void *context, uint32_t worker, uint32_t index) {
    tit_matcher *m = context;
    (void)worker;
    const uint32_t end =
        ((index + 1U) * TIT_GLYPHS_AT_ONCE < m->d.entry_count) ? (index + 1U) * TIT_GLYPHS_AT_ONCE : m->d.entry_count;
    tit_step_back *steps = NULL;
    size_t capacity = 0;
    for (uint32_t i = index * TIT_GLYPHS_AT_ONCE; i < end; ++i) {
        const uint32_t width = m->d.entries[i + 1U].start - m->d.entries[i].start;
        tit_step_back *grown = tit_grow(steps, &capacity, width + 1U, sizeof *grown);
        if (grown == NULL) {
            atomic_store(&m->failed, true);
            break;
        }
        steps = grown;
        improve_entry(m, i, steps);
    }
    tit_drop(steps);
}

/* Puts the words of a batch together. */
static bool place_batch(tit_matcher *m, const tit_batch *b) {
    const tit_words *words = m->d.words;
    bool ok = true;
    for (uint32_t i = b->first; ok && i < b->end;) {
        const uint32_t word = words->glyphs[i].word;
        const tit_word *w = &words->words[word];
        for (; ok && i < b->end && words->glyphs[i].word == word; ++i) {
            const tit_glyph *g = &words->glyphs[i];
            const tit_segment s = {.x = g->x, .width = g->width, .source = m->d.entries[m->d.entry_of[i]].start};
            ok = add_atoms(m, w, &s);
        }
        ok = ok && place_atoms(m, w);
    }
    return ok;
}

static bool add_strip_pieces(tit_matcher *m) {
    m->strip_pieces = m->found->piece_count;
    bool ok = true;
    for (uint32_t i = 0; ok && i < m->grid->strip_count; ++i) {
        const uint32_t word = m->grid->first_word + i;
        const tit_word *w = &m->d.words->words[word];
        ok = add_piece(m, (tit_piece){.word = word, .width = w->width, .height = w->height, .sheet = TIT_LETTERS});
    }
    return ok;
}

/* A region is one piece that is used once. */
static bool add_region_pieces(tit_matcher *m, const tit_regions *regions) {
    const tit_words *words = m->d.words;
    m->region_pieces = m->found->piece_count;
    for (uint32_t i = 0; i < words->count; ++i) {
        const tit_word *w = &words->words[i];
        const tit_piece piece = {
            .word = i,
            .width = w->width,
            .height = w->height,
            .sheet = (w->region != 0U && regions->items[w->region - 1U].is_map) ? TIT_MAPS : TIT_PHOTOS,
        };
        if (w->region != 0U && !add_piece(m, piece)) {
            return false;
        }
        if (w->region != 0U && piece.sheet == TIT_MAPS) {
            const uint32_t spread = regions->items[w->region - 1U].spread;
            m->found->map_area += (uint64_t)w->width * w->height * ((spread != 0U) ? spread : 16U) / 16U;
        }
    }
    return true;
}

static bool place_regions(tit_matcher *m) {
    for (uint32_t i = m->region_pieces; i < m->found->piece_count; ++i) {
        const tit_word *w = &m->d.words->words[m->found->pieces[i].word];
        const uint32_t cut = add_cut(m, (tit_cut){.piece = i, .width = w->width, .height = w->height});
        if (cut == TIT_NONE || !add_place(m, (tit_place){.cut = cut, .x = w->x, .y = w->y})) {
            return false;
        }
    }
    return true;
}

static bool find_glyph_pieces(tit_matcher *m, tit_pool *pool) {
    const tit_words *words = m->d.words;
    size_t columns = 0;
    for (uint32_t i = 0; i < words->count; ++i) {
        const tit_word *w = &words->words[i];
        columns += (w->taken && w->region == 0U && w->tiles == 0U) ? w->width : 0U;
    }
    m->cut_shift = tit_slot_shift(words->glyph_count);
    m->cut_heads = tit_new_zeroed((size_t)1 << (64U - m->cut_shift), sizeof *m->cut_heads);
    m->piece_of = tit_new((columns + 1U) * sizeof *m->piece_of);
    if (m->cut_heads == NULL || m->piece_of == NULL || !tit_make_dictionary(&m->d, pool, words)) {
        return false;
    }
    m->homes = tit_new((m->d.entries[m->d.entry_count].start + 1U) * sizeof *m->homes);
    bool ok = m->homes != NULL;
    for (uint32_t i = 0; ok && i < m->d.batch_count; ++i) {
        ok = place_segments(m, &m->d.batches[i]);
    }
    return ok;
}

tit_matcher *tit_find_pieces(tit_matches *found, tit_pool *pool, const tit_words *words, const tit_regions *regions,
                             const tit_grid *grid) {
    tit_matcher *m = tit_new_zeroed(1, sizeof *m);
    if (m == NULL) {
        return NULL;
    }
    m->d.words = words;
    m->found = found;
    m->grid = grid;
    const bool ok = words->glyph_count < TIT_NONE && (words->glyph_count == 0U || find_glyph_pieces(m, pool)) &&
                    add_strip_pieces(m) && add_region_pieces(m, regions);
    if (!ok) {
        tit_free_matcher(m);
        return NULL;
    }
    return m;
}

bool tit_place_words(tit_matcher *m, tit_pool *pool) {
    bool ok = m->d.words->glyph_count == 0U || link_sheet(m);
    if (ok) {
        tit_pool_run(pool, (m->d.entry_count + TIT_GLYPHS_AT_ONCE - 1U) / TIT_GLYPHS_AT_ONCE, improve_batch, m);
        ok = !atomic_load(&m->failed);
    }
    for (uint32_t i = 0; ok && i < m->d.batch_count; ++i) {
        ok = place_batch(m, &m->d.batches[i]);
    }
    return ok && tit_place_strips(m->grid, m->strip_pieces, m->found) && place_regions(m);
}

void tit_free_matcher(tit_matcher *m) {
    if (m == NULL) {
        return;
    }
    tit_free_dictionary(&m->d);
    tit_drop(m->homes);
    tit_drop(m->piece_of);
    tit_drop(m->sheet_columns);
    tit_free_chains(&m->sheet);
    tit_drop(m->cut_heads);
    tit_drop(m->cut_next);
    tit_drop(m->atoms);
    tit_drop(m);
}

void tit_free_matches(tit_matches *found) {
    tit_drop(found->pieces);
    tit_drop(found->cuts);
    tit_drop(found->places);
    *found = (tit_matches){0};
}
