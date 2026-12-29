#include "leaf_index.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "dictionary.h"
#include "memory.h"
#include "pieces.h"
#include "patches.h"
#include "slots.h"

enum {
    WORD_SHIFT = 10, /* words stand so far below each other, by a power of two, when places are to tell their word */
    MOST_KNOWN = 1 << 20, /* pieces of the leaf that the new glyphs of a slice are compared with */
    PIXELS_OF_A_CUT = 16, /* as readers have it, and four places for each */
    PLACES_OF_A_CUT = 4,
    MOST_PLACES = 1 << 24, /* as readers have it too */
    MOST_NEWS = 1 << 21, /* glyphs of a slice */
    FIRST_SLOTS = 1 << 10,
    MOST_TRIES = 64, /* to find a glyph in a table */
};

#define NOTHING UINT32_MAX

/* Bytes that writing takes at its height, about, what the leaf holds included. */
enum {
    LETTER_WEIGHT = 24, /* for a pixel */
    MAP_WEIGHT = 36,
    PHOTO_WEIGHT = 15,
    PLACE_WEIGHT = 80,
    CUT_WEIGHT = 120,
};

void *tit_extend(void *items, tit_room *r, size_t more, size_t item_size) {
    const size_t need = r->count + more;
    if (need <= r->capacity && items != NULL) {
        return items;
    }
    size_t larger = r->capacity + r->capacity / 4U + 1024U;
    larger = (larger < need) ? need : larger;
    void *grown = (larger <= SIZE_MAX / 2U / item_size) ? realloc(items, larger * item_size) : NULL;
    if (grown != NULL) {
        r->capacity = larger;
    }
    return grown;
}

/* Makes room for cells, and for those that may be read behind the last one. */
static bool extend_cells(tit_leaf *l, size_t more) {
    uint32_t *cells = tit_extend(l->words.cells, &l->cell_room, more + TIT_CELLS_BEHIND, sizeof *cells);
    if (cells == NULL) {
        return false;
    }
    l->words.cells = cells;
    return true;
}

/* A cut that is put on a word. */
typedef struct stamp {
    uint32_t cut;
    uint32_t x;
    uint32_t y;
} stamp;

/* The work of taking the letters of a slice. Its memory goes with the heap. */
typedef struct merge {
    tit_leaf *leaf;
    const tit_slice *slice;
    tit_words words; /* letters that the leaf has, and behind them the words of the slice that have new glyphs */
    size_t glyph_capacity;
    uint32_t known; /* how many the first ones are */
    uint32_t *known_pieces;
    tit_known_glyph *glyphs; /* for each kind of glyphs, what is known or found out */
    uint32_t *news; /* the kinds that the leaf has not seen before, first those that are glyphs */
    uint32_t new_count;
    uint32_t new_cells; /* how many the last ones are, which are cells of a grid */
    uint32_t *word_of; /* for each of them, the one of those words that its first glyph is in */
    tit_matches found; /* in those words */
    tit_spot *corners; /* of each piece found, in the piece of the leaf that has it */
    uint32_t *pieces; /* that one */
    uint32_t *first_place; /* for each word, among those sorted by word */
    uint32_t *places;
} merge;

/* Whether a glyph holds the cells of these atoms and nothing else. */
static bool is_made_of(const tit_leaf *l, const tit_known_glyph *known, const tit_words *words, const tit_glyph *g) {
    if (g->hash != known->hash || g->width != known->width || g->height != known->height || g->ink != known->ink) {
        return false;
    }
    const tit_word *w = &words->words[g->word];
    const uint32_t *cells = words->cells + w->cells + (size_t)g->top * w->width + g->x;
    bool same = true;
    for (uint32_t i = known->first; same && i < known->first + known->count; ++i) {
        const tit_atom *a = &l->atoms[i];
        const tit_word *from = &l->words.words[a->cut.piece];
        same = tit_same_box(cells + (size_t)a->y * w->width + a->x, w->width,
                            l->words.cells + from->cells + (size_t)a->cut.y * from->width + a->cut.x, from->width,
                            a->cut.width, a->cut.height);
    }
    return same;
}

/* Looks up the glyphs of the slice among those of the leaf. */
static bool sort_kinds(merge *m) {
    const tit_leaf *l = m->leaf;
    const tit_slice *s = m->slice;
    m->glyphs = tit_new((s->kind_count + 1U) * sizeof *m->glyphs);
    m->news = tit_new((s->kind_count + 1U) * sizeof *m->news);
    if (m->glyphs == NULL || m->news == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < s->kind_count; ++i) {
        const tit_glyph *g = &s->kinds[i];
        if (g->word == NOTHING) { /* it stands nowhere */
            m->glyphs[i] = (tit_known_glyph){0};
            continue;
        }
        const uint32_t mask = l->known_slot_count - 1U;
        uint32_t at = tit_slot(g->hash, 32U) & mask;
        uint32_t tries = (l->known_slots != NULL) ? MOST_TRIES : 0U;
        for (; tries > 0U && l->known_slots[at] != 0U; --tries, at = (at + 1U) & mask) {
            if (is_made_of(l, &l->known[l->known_slots[at] - 1U], &s->page.words, g)) {
                break;
            }
        }
        if (tries > 0U && l->known_slots[at] != 0U) {
            m->glyphs[i] = l->known[l->known_slots[at] - 1U];
        } else {
            m->glyphs[i] = (tit_known_glyph){.hash = g->hash, .width = g->width, .height = g->height};
            m->news[m->new_count++] = i;
            m->new_cells += (g->word >= s->first_strip) ? 1U : 0U; /* these kinds come last */
        }
    }
    m->new_count -= m->new_cells;
    return true;
}

static bool enlarge_known(tit_leaf *l) {
    const uint32_t count = (l->known_slot_count == 0U) ? FIRST_SLOTS : l->known_slot_count * 2U;
    uint32_t *slots = calloc(count, sizeof *slots);
    if (slots == NULL) {
        return false;
    }
    free(l->known_slots);
    l->known_slots = slots;
    l->known_slot_count = count;
    for (uint32_t i = 0; i < l->known_room.count; ++i) {
        uint32_t at = tit_slot(l->known[i].hash, 32U) & (count - 1U);
        while (slots[at] != 0U) {
            at = (at + 1U) & (count - 1U);
        }
        slots[at] = i + 1U;
    }
    return true;
}

static bool keep_glyphs(merge *m) {
    tit_leaf *l = m->leaf;
    const uint32_t count = m->new_count + m->new_cells;
    tit_known_glyph *known = tit_extend(l->known, &l->known_room, count, sizeof *known);
    if (known == NULL) {
        return false;
    }
    l->known = known;
    for (uint32_t i = 0; i < count; ++i) {
        if ((l->known_room.count + 1U) * 2U > l->known_slot_count && !enlarge_known(l)) {
            return false;
        }
        const tit_known_glyph *g = &m->glyphs[m->news[i]];
        uint32_t at = tit_slot(g->hash, 32U) & (l->known_slot_count - 1U);
        while (l->known_slots[at] != 0U) {
            at = (at + 1U) & (l->known_slot_count - 1U);
        }
        known[l->known_room.count++] = *g;
        l->known_slots[at] = (uint32_t)l->known_room.count;
    }
    l->weight += count * (sizeof *known + sizeof *l->known_slots);
    return true;
}

static int compare_numbers(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a;
    const uint32_t y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/*
 * Lists the pieces that new glyphs are compared with: those that have columns in common with them, and those that the
 * glyphs beside them in their words are put together from, or these would be new once more.
 */
static bool list_known(merge *m) {
    tit_leaf *l = m->leaf;
    const tit_words *own = &m->slice->page.words;
    m->known_pieces = tit_new((l->piece_room.count + 1U) * sizeof *m->known_pieces);
    if (m->known_pieces == NULL) {
        return false;
    }
    tit_start_list(l);
    uint32_t last = NOTHING;
    for (uint32_t i = 0; i < m->new_count; ++i) {
        const uint32_t word = m->slice->kinds[m->news[i]].word;
        if (word == last) {
            continue;
        }
        last = word;
        for (uint32_t g = m->slice->first_glyphs[word]; g < own->glyph_count && own->glyphs[g].word == word; ++g) {
            const tit_known_glyph *known = &m->glyphs[m->slice->kind_of[g]];
            for (uint32_t k = known->first; k < known->first + known->count; ++k) {
                tit_list_piece(l, l->atoms[k].cut.piece, m->known_pieces, &m->known);
            }
            if (known->count == 0U) {
                tit_find_alike(l, tit_glyph_columns(own, &own->glyphs[g]), own->glyphs[g].width, m->known_pieces,
                               &m->known);
            }
        }
    }
    m->known = (m->known < MOST_KNOWN) ? m->known : MOST_KNOWN;
    if (m->known > 0U) {
        qsort(m->known_pieces, m->known, sizeof *m->known_pieces, compare_numbers);
    }
    return true;
}

static uint32_t glyphs_before(const tit_leaf *l, uint32_t piece) {
    return (piece == 0U) ? 0U : l->glyph_ends[piece - 1U];
}

/* Makes words of the known letters and of the slice's words that have new glyphs. */
static bool gather_words(merge *m) {
    tit_leaf *l = m->leaf;
    const tit_words *own = &m->slice->page.words;
    const uint32_t kinds = m->new_count;
    size_t cells = 0;
    size_t columns = 0;
    size_t glyphs = 0;
    m->word_of = tit_new((kinds + 1U) * sizeof *m->word_of);
    m->words.words = tit_new(((size_t)m->known + kinds + 1U) * sizeof *m->words.words);
    static_assert(MOST_NEWS + MOST_KNOWN < UINT32_MAX >> WORD_SHIFT, "all words have a place");
    if (m->word_of == NULL || m->words.words == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < m->known; ++i) {
        const uint32_t piece = m->known_pieces[i];
        m->words.words[i] = l->words.words[piece];
        m->words.words[i].y = i << WORD_SHIFT;
        columns += l->words.words[piece].width;
        glyphs += l->glyph_ends[piece] - glyphs_before(l, piece);
    }
    m->words.count = m->known;
    uint32_t *numbers = tit_new((own->count + 1U) * sizeof *numbers); /* of the words among those that are matched */
    uint32_t *sources = tit_new((kinds + 1U) * sizeof *sources);
    if (numbers == NULL || sources == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < own->count; ++i) {
        numbers[i] = NOTHING;
    }
    for (uint32_t i = 0; i < kinds; ++i) {
        const uint32_t word = m->slice->kinds[m->news[i]].word;
        if (numbers[word] == NOTHING) {
            tit_word *w = &m->words.words[m->words.count];
            *w = own->words[word];
            w->x = 0;
            w->y = m->words.count << WORD_SHIFT;
            cells += (size_t)w->width * w->height;
            columns += w->width;
            sources[m->words.count - m->known] = word;
            numbers[word] = m->words.count++;
        }
        m->word_of[i] = numbers[word];
    }
    const bool has_cells = extend_cells(l, cells);
    m->words.columns = tit_new((columns + 1U) * sizeof *m->words.columns); /* numbered from 0, as matching wants */
    m->glyph_capacity = glyphs + own->glyph_count + 1U;
    m->words.glyphs = tit_new(m->glyph_capacity * sizeof *m->words.glyphs);
    if (!has_cells || m->words.columns == NULL || m->words.glyphs == NULL) {
        return false;
    }
    m->words.cells = l->words.cells;
    m->words.view = &l->view;
    columns = 0;
    for (uint32_t i = 0; i < m->known; ++i) {
        const uint32_t piece = m->known_pieces[i];
        tit_word *w = &m->words.words[i];
        memcpy(m->words.columns + columns, l->words.columns + w->columns, w->width * sizeof *m->words.columns);
        w->columns = (uint32_t)columns;
        columns += w->width;
        for (uint32_t g = glyphs_before(l, piece); g < l->glyph_ends[piece]; ++g) {
            m->words.glyphs[m->words.glyph_count] = l->words.glyphs[g];
            m->words.glyphs[m->words.glyph_count++].word = i;
        }
    }
    cells = l->cell_room.count;
    for (uint32_t i = m->known; i < m->words.count; ++i) {
        const uint32_t word = sources[i - m->known];
        tit_word *w = &m->words.words[i];
        memcpy(m->words.cells + cells, own->cells + w->cells, (size_t)w->width * w->height * sizeof *own->cells);
        memcpy(m->words.columns + columns, own->columns + w->columns, w->width * sizeof *m->words.columns);
        for (uint32_t g = m->slice->first_glyphs[word]; g < own->glyph_count && own->glyphs[g].word == word; ++g) {
            m->words.glyphs[m->words.glyph_count] = own->glyphs[g];
            m->words.glyphs[m->words.glyph_count++].word = i;
        }
        w->cells = cells;
        w->columns = (uint32_t)columns;
        cells += (size_t)w->width * w->height;
        columns += w->width;
    }
    return true;
}

/* Notes which piece of the leaf has what each piece that was found holds; new ones will be behind all others. */
static bool settle_pieces(merge *m) {
    const uint32_t count = m->found.piece_count;
    m->pieces = tit_new((count + 1U) * sizeof *m->pieces);
    m->corners = tit_new((count + 1U) * sizeof *m->corners);
    uint32_t next = (uint32_t)m->leaf->piece_room.count;
    for (uint32_t i = 0; m->pieces != NULL && m->corners != NULL && i < count; ++i) {
        const tit_piece *p = &m->found.pieces[i];
        const bool is_known = p->word < m->known;
        m->pieces[i] = is_known ? m->known_pieces[p->word] : next++;
        m->corners[i] = is_known ? (tit_spot){.x = p->x, .y = p->y} : (tit_spot){0};
    }
    return m->pieces != NULL && m->corners != NULL;
}

static bool sort_places(merge *m) {
    const tit_matches *found = &m->found;
    m->first_place = tit_new_zeroed((size_t)m->words.count + 2U, sizeof *m->first_place);
    m->places = tit_new((found->place_count + 1U) * sizeof *m->places);
    if (m->first_place == NULL || m->places == NULL) {
        return false;
    }
    uint32_t *next = m->first_place + 1;
    for (uint32_t i = 0; i < found->place_count; ++i) {
        next[(found->places[i].y >> WORD_SHIFT) + 1U] += 1U;
    }
    for (uint32_t i = 0; i < m->words.count; ++i) {
        next[i + 1U] += next[i];
    }
    for (uint32_t i = 0; i < found->place_count; ++i) {
        m->places[next[found->places[i].y >> WORD_SHIFT]++] = i;
    }
    return true;
}

/* Lists what the first glyph of a kind shows of the boxes that its word is put together from, without empty edges. */
static bool add_atoms(merge *m, uint32_t index) {
    tit_leaf *l = m->leaf;
    tit_known_glyph *known = &m->glyphs[m->news[index]];
    const tit_glyph *g = &m->slice->kinds[m->news[index]];
    const uint32_t word = m->word_of[index];
    known->first = (uint32_t)l->atom_room.count;
    for (uint32_t i = m->first_place[word]; i < m->first_place[word + 1U]; ++i) {
        const tit_place *place = &m->found.places[m->places[i]];
        const tit_cut *box = &m->found.cuts[place->cut];
        const tit_piece *piece = &m->found.pieces[box->piece];
        const uint32_t top = place->y - (word << WORD_SHIFT);
        uint32_t left = (g->x > place->x) ? g->x : place->x;
        uint32_t right = (g->x + g->width < place->x + box->width) ? g->x + g->width : place->x + box->width;
        /* The columns of the piece that lie on column 0 of the word, and on those behind it. */
        const tit_column *columns =
            m->words.columns + m->words.words[piece->word].columns + piece->x + box->x - (size_t)place->x;
        while (left < right && columns[left].end == 0U) {
            left += 1U;
        }
        while (left < right && columns[right - 1U].end == 0U) {
            right -= 1U;
        }
        if (left >= right) {
            continue;
        }
        uint32_t upper = 0;
        uint32_t lower = 0;
        tit_find_column_rows(columns + left, right - left, &upper, &lower);
        const uint32_t box_top = piece->y + box->y;
        const uint32_t first = (upper > box_top) ? upper : box_top;
        const uint32_t end = (lower < box_top + box->height) ? lower : box_top + box->height;
        if (first >= end) {
            continue;
        }
        tit_atom *atoms = tit_extend(l->atoms, &l->atom_room, 1U, sizeof *atoms);
        if (atoms == NULL) {
            return false;
        }
        l->atoms = atoms;
        known->count += 1U;
        for (uint32_t x = left; x < right; ++x) {
            known->ink += columns[x].ink;
        }
        atoms[l->atom_room.count++] = (tit_atom){
            .cut = {.piece = m->pieces[box->piece],
                    .x = m->corners[box->piece].x + box->x + (left - place->x),
                    .y = m->corners[box->piece].y + first - piece->y,
                    .width = right - left,
                    .height = end - first},
            .x = left - g->x,
            .y = top + (first - box_top) - g->top,
            .is_full = first == upper && end == lower,
        };
    }
    return true;
}

/* Puts the glyphs of the slice together, and finds out whether its words take few enough places. */
static bool list_atoms(merge *m, bool *fits) {
    const tit_slice *s = m->slice;
    uint32_t *atoms_of = tit_new((s->pattern_count + 1U) * sizeof *atoms_of);
    if (atoms_of == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < m->new_count; ++i) {
        if (!add_atoms(m, i)) {
            return false;
        }
    }
    uint64_t cuts = s->region_count;
    uint64_t places = s->region_count;
    for (uint32_t i = 0; i < s->pattern_count; ++i) {
        atoms_of[i] = 0;
        for (uint32_t g = s->patterns[i].first; g < s->patterns[i].first + s->patterns[i].count; ++g) {
            atoms_of[i] += m->glyphs[s->signs[g].kind].count;
        }
        cuts += atoms_of[i];
    }
    for (uint32_t i = 0; i < s->use_count; ++i) {
        places += atoms_of[s->uses[i].pattern];
    }
    const uint64_t most = (uint64_t)s->page.view.width * s->page.view.height / PIXELS_OF_A_CUT;
    *fits = cuts <= most && places <= most * PLACES_OF_A_CUT && places <= MOST_PLACES - m->leaf->place_room.count;
    return true;
}

static uint32_t slot_of(const tit_leaf *l, const tit_cut *c) {
    const uint64_t key = ((uint64_t)c->piece << 32U | c->x << 16U | c->y) * UINT64_C(0xD6E8FEB86659FD93);
    return tit_slot(key ^ ((uint64_t)c->width << 16U | c->height), 32U) & (l->slot_count - 1U);
}

static bool enlarge_slots(tit_leaf *l) {
    const uint32_t count = (l->slot_count == 0U) ? FIRST_SLOTS : l->slot_count * 2U;
    uint32_t *slots = calloc(count, sizeof *slots);
    if (slots == NULL) {
        return false;
    }
    free(l->slots);
    l->slots = slots;
    l->slot_count = count;
    for (uint32_t i = 0; i < l->cut_room.count; ++i) {
        uint32_t at = slot_of(l, &l->matches.cuts[i]);
        while (slots[at] != 0U) {
            at = (at + 1U) & (count - 1U);
        }
        slots[at] = i + 1U;
    }
    return true;
}

/* The slot of a cut that is known, or a free one. There is always one. */
static uint32_t find_slot(const tit_leaf *l, const tit_cut *cut) {
    uint32_t at = slot_of(l, cut);
    for (; l->slots[at] != 0U; at = (at + 1U) & (l->slot_count - 1U)) {
        const tit_cut *c = &l->matches.cuts[l->slots[at] - 1U];
        if (c->piece == cut->piece && c->x == cut->x && c->y == cut->y && c->width == cut->width &&
            c->height == cut->height) {
            break;
        }
    }
    return at;
}

/* The number of a cut, which is new or known, or NOTHING when memory runs out. */
static uint32_t find_cut(tit_leaf *l, const tit_cut *cut) {
    if (l->cut_room.count * 2U >= l->slot_count && !enlarge_slots(l)) {
        return NOTHING;
    }
    const uint32_t at = find_slot(l, cut);
    if (l->slots[at] != 0U) {
        return l->slots[at] - 1U;
    }
    tit_cut *cuts = tit_extend(l->matches.cuts, &l->cut_room, 1U, sizeof *cuts);
    if (cuts == NULL) {
        return NOTHING;
    }
    l->matches.cuts = cuts;
    cuts[l->cut_room.count] = *cut;
    cuts[l->cut_room.count].uses = 0;
    l->weight += CUT_WEIGHT;
    l->slots[at] = (uint32_t)++l->cut_room.count;
    return l->slots[at] - 1U;
}

static bool reserve_pieces(tit_leaf *l, size_t more) {
    tit_word *words = tit_extend(l->words.words, &l->word_room, more, sizeof *words);
    l->words.words = (words != NULL) ? words : l->words.words;
    tit_piece *pieces = tit_extend(l->matches.pieces, &l->piece_room, more, sizeof *pieces);
    l->matches.pieces = (pieces != NULL) ? pieces : l->matches.pieces;
    uint32_t *ends = tit_extend(l->glyph_ends, &l->glyph_end_room, more, sizeof *ends);
    l->glyph_ends = (ends != NULL) ? ends : l->glyph_ends;
    uint32_t *letters = tit_extend(l->letters, &l->letter_room, more, sizeof *letters);
    l->letters = (letters != NULL) ? letters : l->letters;
    return words != NULL && pieces != NULL && ends != NULL && letters != NULL;
}

/* Adds a piece whose cells stand behind all others already. */
static void add_piece(tit_leaf *l, uint32_t width, uint32_t height, tit_sheet_kind sheet) {
    const uint32_t number = (uint32_t)l->piece_room.count;
    const size_t pixels = (size_t)width * height;
    l->words.words[number] = (tit_word){
        .width = width,
        .height = height,
        .ink = UINT32_MAX,
        .is_mixed = true,
        .taken = true,
        .cells = l->cell_room.count,
        .columns = (uint32_t)l->column_room.count,
    };
    l->matches.pieces[number] = (tit_piece){.word = number, .width = width, .height = height, .sheet = sheet};
    l->glyph_ends[number] = glyphs_before(l, number);
    l->word_room.count += 1U;
    l->piece_room.count += 1U;
    l->glyph_end_room.count += 1U;
    l->cell_room.count += pixels;
    l->words.count = number + 1U;
    if (sheet == TIT_LETTERS) {
        l->letters[l->letter_room.count++] = number;
        l->column_room.count += width;
    }
    l->weight += pixels * ((sheet == TIT_LETTERS) ? LETTER_WEIGHT : (sheet == TIT_MAPS) ? MAP_WEIGHT : PHOTO_WEIGHT);
}

/* Keeps boxes of words as pieces. The words may lie in the leaf itself, behind all pieces, which then close ranks. */
static bool keep_boxes(tit_leaf *l, const tit_words *words, const tit_piece *boxes, uint32_t count) {
    const uint32_t first = (uint32_t)l->piece_room.count;
    size_t pixels = 0;
    size_t columns = 0;
    for (uint32_t i = 0; i < count; ++i) {
        pixels += (size_t)boxes[i].width * boxes[i].height;
        columns += boxes[i].width;
    }
    uint32_t *copy = tit_new((pixels + 1U) * sizeof *copy);
    if (copy == NULL || !reserve_pieces(l, count)) {
        return false;
    }
    uint32_t *to = copy;
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t y = 0; y < boxes[i].height; ++y, to += boxes[i].width) {
            memcpy(to, tit_piece_cells(words, &boxes[i], y), boxes[i].width * sizeof *to);
        }
    }
    const bool has_cells = extend_cells(l, pixels);
    tit_column *more_columns = tit_extend(l->words.columns, &l->column_room, columns, sizeof *more_columns);
    l->words.columns = (more_columns != NULL) ? more_columns : l->words.columns;
    if (!has_cells || more_columns == NULL) {
        return false;
    }
    memcpy(l->words.cells + l->cell_room.count, copy, pixels * sizeof *copy);
    for (uint32_t i = 0; i < count; ++i) {
        add_piece(l, boxes[i].width, boxes[i].height, TIT_LETTERS);
    }
    tit_drop(copy);
    tit_words news = l->words;
    size_t capacity = 0;
    news.glyphs = NULL;
    news.glyph_count = 0;
    if (!tit_index_words(&news, first, l->words.count, &capacity)) {
        return false;
    }
    tit_glyph *glyphs = tit_extend(l->words.glyphs, &l->glyph_room, news.glyph_count, sizeof *glyphs);
    if (glyphs == NULL) {
        return false;
    }
    l->words.glyphs = glyphs;
    size_t next = 0;
    for (uint32_t i = first; i < l->words.count; ++i) {
        for (; next < news.glyph_count && news.glyphs[next].word == i; ++next) {
            glyphs[l->glyph_room.count++] = news.glyphs[next];
        }
        l->glyph_ends[i] = (uint32_t)l->glyph_room.count;
    }
    tit_drop(news.glyphs);
    return true;
}

/* Keeps the pieces that are new. */
static bool keep_pieces(merge *m) {
    tit_piece *boxes = tit_new((m->found.piece_count + 1U) * sizeof *boxes);
    uint32_t count = 0;
    for (uint32_t i = 0; boxes != NULL && i < m->found.piece_count; ++i) {
        if (m->found.pieces[i].word >= m->known) {
            boxes[count++] = m->found.pieces[i];
        }
    }
    return boxes != NULL && keep_boxes(m->leaf, &m->words, boxes, count);
}

static bool is_blank(const tit_words *words, uint32_t word, uint32_t x, uint32_t end) {
    const tit_column *columns = words->columns + words->words[word].columns;
    while (x < end && columns[x].end == 0U) {
        x += 1U;
    }
    return x >= end;
}

/*
 * Keeps the new cells of the grid as they are, several in one piece where they stand side by side. Letters that come
 * so often are not worth putting together from others.
 */
static bool keep_cells(merge *m) {
    tit_leaf *l = m->leaf;
    const tit_words *words = &m->slice->page.words;
    const uint32_t *news = m->news + m->new_count;
    tit_piece *boxes = tit_new((m->new_cells + 1U) * sizeof *boxes);
    tit_atom *atoms = tit_extend(l->atoms, &l->atom_room, m->new_cells, sizeof *atoms);
    l->atoms = (atoms != NULL) ? atoms : l->atoms;
    if (boxes == NULL || atoms == NULL) {
        return false;
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < m->new_cells;) {
        const uint32_t first = i;
        const tit_glyph *g = &m->slice->kinds[news[i]];
        uint32_t top = g->top;
        uint32_t bottom = g->top + g->height;
        uint32_t end = g->x + g->width;
        for (++i; i < m->new_cells; ++i) {
            const tit_glyph *next = &m->slice->kinds[news[i]];
            if (next->word != g->word || next->x < end || !is_blank(words, g->word, end, next->x)) {
                break;
            }
            top = (next->top < top) ? next->top : top;
            bottom = (next->top + next->height > bottom) ? next->top + next->height : bottom;
            end = next->x + next->width;
        }
        for (uint32_t k = first; k < i; ++k) {
            const tit_glyph *own = &m->slice->kinds[news[k]];
            m->glyphs[news[k]].ink = own->ink;
            m->glyphs[news[k]].first = (uint32_t)l->atom_room.count;
            m->glyphs[news[k]].count = 1U;
            atoms[l->atom_room.count++] = (tit_atom){
                .cut = {.piece = (uint32_t)l->piece_room.count + count,
                        .x = own->x - g->x,
                        .y = own->top - top,
                        .width = own->width,
                        .height = own->height},
                .is_full = true,
            };
        }
        boxes[count++] = (tit_piece){.word = g->word, .x = g->x, .y = top, .width = end - g->x, .height = bottom - top};
    }
    return keep_boxes(l, words, boxes, count);
}

static bool add_place(tit_leaf *l, uint32_t cut, uint32_t x, uint32_t y) {
    tit_place *places = tit_extend(l->matches.places, &l->place_room, 1U, sizeof *places);
    if (places == NULL) {
        return false;
    }
    l->matches.places = places;
    places[l->place_room.count++] = (tit_place){.cut = cut, .x = x, .y = y};
    l->matches.cuts[cut].uses += 1U;
    l->weight += PLACE_WEIGHT;
    return true;
}

/* Whether a cut is there already. The table has been made. */
static bool has_cut(const tit_leaf *l, const tit_cut *cut) {
    return l->slots[find_slot(l, cut)] != 0U;
}

/* A box around two atoms that a piece has just as the word does, with nothing else in it. False when it does not. */
static bool join_atoms(const tit_leaf *l, const tit_atom *a, const tit_atom *b, tit_atom *both) {
    if (a->cut.piece != b->cut.piece || !a->is_full || !b->is_full || b->x < a->x + a->cut.width ||
        b->x - a->x != b->cut.x - a->cut.x || b->y - a->y != b->cut.y - a->cut.y) {
        return false;
    }
    const tit_column *columns = l->words.columns + l->words.words[a->cut.piece].columns;
    for (uint32_t x = a->cut.x + a->cut.width; x < b->cut.x; ++x) {
        if (columns[x].end != 0U) {
            return false;
        }
    }
    const uint32_t top = (a->cut.y < b->cut.y) ? a->cut.y : b->cut.y;
    const uint32_t a_end = a->cut.y + a->cut.height;
    const uint32_t b_end = b->cut.y + b->cut.height;
    *both = (tit_atom){
        /* which may be one of the two */
        .cut = {.piece = a->cut.piece,
                .x = a->cut.x,
                .y = top,
                .width = b->cut.x + b->cut.width - a->cut.x,
                .height = ((a_end > b_end) ? a_end : b_end) - top},
        .x = a->x,
        .y = a->y - (a->cut.y - top),
        .is_full = true,
    };
    return true;
}

/* Puts a word together from atoms, several at once where a piece has them together and it pays. */
static bool place_word(tit_leaf *l, const tit_atom *atoms, uint32_t count, stamp *stamps, uint32_t *stamp_count) {
    for (uint32_t i = 0; i < count;) {
        tit_atom best = atoms[i];
        tit_atom all = best;
        uint32_t cost = has_cut(l, &best.cut) ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
        uint32_t end = i + 1U;
        for (uint32_t k = i + 1U; k < count && join_atoms(l, &all, &atoms[k], &all); ++k) {
            const bool is_there = has_cut(l, &all.cut);
            cost += has_cut(l, &atoms[k].cut) ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
            if (is_there || cost > TIT_NEW_CUT_BITS) {
                cost = is_there ? TIT_USED_CUT_BITS : TIT_NEW_CUT_BITS;
                best = all;
                end = k + 1U;
            }
        }
        const uint32_t cut = find_cut(l, &best.cut);
        if (cut == NOTHING) {
            return false;
        }
        stamps[(*stamp_count)++] = (stamp){.cut = cut, .x = best.x, .y = best.y};
        i = end;
    }
    return true;
}

static bool keep_places(merge *m) {
    tit_leaf *l = m->leaf;
    const tit_slice *s = m->slice;
    uint32_t *ends = tit_new((s->pattern_count + 1U) * sizeof *ends);
    stamp *stamps = NULL;
    size_t capacity = 0;
    uint32_t count = 0;
    tit_atom *atoms = NULL;
    size_t atom_capacity = 0;
    if (ends == NULL || (l->slots == NULL && !enlarge_slots(l))) {
        return false;
    }
    for (uint32_t i = 0; i < s->pattern_count; ++i) {
        uint32_t own = 0;
        for (uint32_t g = s->patterns[i].first; g < s->patterns[i].first + s->patterns[i].count; ++g) {
            const tit_sign *sign = &s->signs[g];
            const tit_known_glyph *known = &m->glyphs[sign->kind];
            tit_atom *grown = tit_grow(atoms, &atom_capacity, (size_t)own + known->count, sizeof *grown);
            if (grown == NULL) {
                return false;
            }
            atoms = grown;
            for (uint32_t k = known->first; k < known->first + known->count; ++k) {
                atoms[own] = l->atoms[k];
                atoms[own].x += sign->x;
                atoms[own++].y += sign->y;
            }
        }
        stamp *grown = tit_grow(stamps, &capacity, (size_t)count + own, sizeof *grown);
        if (grown == NULL || !place_word(l, atoms, own, grown, &count)) {
            return false;
        }
        stamps = grown;
        ends[i] = count;
    }
    const uint32_t top = s->first - l->first;
    for (uint32_t i = 0; i < s->use_count; ++i) {
        const tit_use *use = &s->uses[i];
        for (uint32_t k = (use->pattern > 0U) ? ends[use->pattern - 1U] : 0U; k < ends[use->pattern]; ++k) {
            if (!add_place(l, stamps[k].cut, use->x + stamps[k].x, top + use->y + stamps[k].y)) {
                return false;
            }
        }
    }
    return true;
}

/* Lets the leaf forget what it took since it was like the older one, which its cuts and places do not know of yet. */
static void go_back(tit_leaf *l, const tit_leaf *old) {
    l->words.count = old->words.count;
    l->word_room.count = old->word_room.count;
    l->cell_room.count = old->cell_room.count;
    l->column_room.count = old->column_room.count;
    l->glyph_room.count = old->glyph_room.count;
    l->glyph_end_room.count = old->glyph_end_room.count;
    l->letter_room.count = old->letter_room.count;
    l->atom_room.count = old->atom_room.count;
    l->piece_room.count = old->piece_room.count;
    l->weight = old->weight;
}

/* Finds out what the new glyphs have in common with the letters that are there, and with each other. */
static bool match_glyphs(merge *m) {
    static const tit_regions no_regions = {0};
    static const tit_grid no_grid = {0};
    if (!list_known(m) || !gather_words(m)) {
        return false;
    }
    tit_matcher *matcher = tit_find_pieces(&m->found, m->leaf->pool, &m->words, &no_regions, &no_grid);
    return matcher != NULL && tit_place_words(matcher, m->leaf->pool) && settle_pieces(m) && sort_places(m);
}

bool tit_take_letters(tit_leaf *l, const tit_slice *slice, bool *fits) {
    merge m = {.leaf = l, .slice = slice};
    const tit_leaf old = *l;
    *fits = true;
    if (slice->use_count == 0U) {
        return true;
    }
    if (slice->kind_count > MOST_NEWS) {
        *fits = false;
        return true;
    }
    /* What is kept from here on may be forgotten again, so it is not in the index yet. */
    if (!tit_index_pieces(l) || !sort_kinds(&m) || (m.new_cells > 0U && !keep_cells(&m)) ||
        (m.new_count > 0U && !match_glyphs(&m)) || !list_atoms(&m, fits)) {
        return false;
    }
    if (!*fits) {
        go_back(l, &old);
        return true;
    }
    return (m.new_count == 0U || keep_pieces(&m)) && keep_glyphs(&m) && keep_places(&m);
}

bool tit_take_regions(tit_leaf *l, const tit_slice *slice) {
    for (uint32_t i = 0; i < slice->region_count; ++i) {
        const tit_slice_region *r = &slice->regions[i];
        const size_t pixels = (size_t)r->width * r->height;
        if (!extend_cells(l, pixels) || !reserve_pieces(l, 1U)) {
            return false;
        }
        memcpy(l->words.cells + l->cell_room.count, r->cells, pixels * sizeof *r->cells);
        const uint32_t piece = (uint32_t)l->piece_room.count;
        l->matches.map_area += r->is_map ? (uint64_t)pixels * ((r->spread != 0U) ? r->spread : 16U) / 16U : 0U;
        add_piece(l, r->width, r->height, r->is_map ? TIT_MAPS : TIT_PHOTOS);
        const uint32_t cut = find_cut(l, &(tit_cut){.piece = piece, .width = r->width, .height = r->height});
        if (cut == NOTHING || !add_place(l, cut, r->x, slice->first - l->first + r->y)) {
            return false;
        }
    }
    return true;
}
