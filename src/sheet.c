#include "sheet.h"

#include <stdatomic.h>
#include <string.h>

#include "deep.h"
#include "drawing.h"
#include "inks.h"
#include "join.h"
#include "letters.h"
#include "logarithm.h"
#include "learned_groups.h"
#include "memory.h"
#include "packing.h"
#include "photo.h"
#include "photo_deep.h"
#include "recut.h"
#include "sort.h"

enum {
    ROWS_AT_ONCE = 64,
    TALL = 1 << 16, /* rows of a sheet, about, from where on it becomes wider instead */
    MOST_PACKED = 4096, /* pieces for which a place is looked for with care */
    SPARSE_FILL = 3, /* so many of */
    SPARSE_SHEET = 4, /* so many pixels are covered at least on a sheet that needs no more care */
    LEAST_RECUT = 1 << 14, /* pixels of a sheet that is worth it */
    PLACE_PIXELS = 64, /* that take as long as one more place, about */
    FIRST_WEIGHT = 15, /* of changes against places, in tenths, when pieces are sorted */
    DENSE_FILL = 5, /* the same for letters */
    DENSE_SHEET = 6,
    LOW_SHEET = 256, /* rows of letters that are in groups as wide as the sheet */
    LINE_ROWS = 16, /* of a sheet, for each of which one more may be there so that letters do not lie across lines */
    MAX_COLOURS = 32768, /* readers hold places in the palette in 16 bits with a sign */
};

/* A piece with its place on the sheet. */
typedef struct placed_piece {
    tit_piece piece;
    tit_spot corner;
} placed_piece;

typedef struct sheet {
    const tit_words *words;
    const tit_matches *matches;
    const tit_joined *joined; /* the letters among them */
    tit_sheet_kind kind;
    bool is_part; /* of a long page, which has more sheets like it */
    tit_spot *corners; /* of each piece, whatever its sheet */
    placed_piece *own; /* those of this sheet, while others are still sorted; not for letters */
    uint32_t own_count;
    uint32_t grid; /* as for the packing of boxes */
    uint32_t width;
    uint32_t height;
    tit_stretch stretches[TIT_MAX_CLASSES];
    uint32_t classes;
} sheet;

/* A piece that gets a place of its own; that of letters is for all of their row. */
static bool has_own_place(const sheet *s, uint32_t piece) {
    return s->matches->pieces[piece].sheet == s->kind && (s->kind != TIT_LETTERS || s->joined->heads[piece] == piece);
}

/* What it takes there, as a width and a height. */
static tit_spot size_of(const sheet *s, uint32_t piece) {
    const tit_piece *p = &s->matches->pieces[piece];
    return (s->kind == TIT_LETTERS) ? s->joined->sizes[piece] : (tit_spot){.x = p->width, .y = p->height};
}

/* Fills shelves with the pieces that the keys name, one class behind the other. */
static void fill_shelves(sheet *s, const uint64_t *keys, uint32_t count, uint32_t limit) {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t shelf = 0;
    uint32_t last = 0;
    uint32_t height = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = (uint32_t)keys[k];
        const uint32_t pixel_class = s->matches->pieces[i].pixel_class;
        const tit_spot size = size_of(s, i);
        const bool new_class = k > 0U && pixel_class != last;
        const bool new_height = s->kind == TIT_MAPS && k > 0U && size.y != height;
        height = size.y;
        x = tit_clear_of_lines(x, size.x, s->grid);
        if (x + size.x > limit || new_class || new_height) {
            x = 0;
            y += shelf;
            shelf = 0;
        }
        if (new_class) {
            s->stretches[s->classes] = (tit_stretch){.end = y, .pixel_class = s->classes};
            s->classes += 1U;
        }
        last = pixel_class;
        y = (x == 0U) ? tit_clear_of_lines(y, size.y, s->grid) : y;
        s->corners[i] = (tit_spot){.x = x, .y = y};
        x += size.x;
        s->width = (x > s->width) ? x : s->width;
        shelf = (size.y > shelf) ? size.y : shelf;
    }
    s->height = y + shelf;
}

/* Fills the sheet more densely below what is there, which takes longer: what is left empty costs time for all. */
static bool fill_densely(sheet *s, const uint64_t *keys, uint32_t count, uint32_t limit) {
    const tit_packing packing = {.limit = limit, .top = s->height, .grid = s->grid};
    tit_box *boxes = tit_new((size_t)count * sizeof *boxes);
    if (boxes == NULL) {
        return false;
    }
    for (uint32_t k = 0; k < count; ++k) {
        const tit_spot size = size_of(s, (uint32_t)keys[k]);
        boxes[k] = (tit_box){.width = size.x, .height = size.y};
    }
    const bool ok = tit_pack_boxes(boxes, count, &packing);
    for (uint32_t k = 0; ok && k < count; ++k) {
        const tit_box *b = &boxes[k];
        s->corners[(uint32_t)keys[k]] = (tit_spot){.x = b->x, .y = b->y};
        s->width = (b->x + b->width > s->width) ? b->x + b->width : s->width;
        s->height = (b->y + b->height > s->height) ? b->y + b->height : s->height;
    }
    tit_drop(boxes);
    return ok;
}

/* The same for each class behind the other. */
static bool fill_classes_densely(sheet *s, const uint64_t *keys, uint32_t count, uint32_t limit) {
    s->width = 0;
    s->height = 0;
    s->classes = 0;
    bool ok = true;
    for (uint32_t first = 0; ok && first < count;) {
        const uint32_t pixel_class = s->matches->pieces[(uint32_t)keys[first]].pixel_class;
        uint32_t end = first + 1U;
        while (end < count && s->matches->pieces[(uint32_t)keys[end]].pixel_class == pixel_class) {
            end += 1U;
        }
        ok = fill_densely(s, keys + first, end - first, limit);
        if (end < count) {
            s->stretches[s->classes] = (tit_stretch){.end = s->height, .pixel_class = s->classes};
            s->classes += 1U;
        }
        first = end;
    }
    return ok;
}

/* Notes the pieces that the keys name with their places. */
static bool note_own(sheet *s, const uint64_t *keys, uint32_t count) {
    tit_drop(s->own);
    s->own = tit_new(((size_t)count + 1U) * sizeof *s->own);
    s->own_count = count;
    for (uint32_t k = 0; s->own != NULL && k < count; ++k) {
        const uint32_t i = (uint32_t)keys[k];
        s->own[k] = (placed_piece){.piece = s->matches->pieces[i], .corner = s->corners[i]};
    }
    return s->own != NULL;
}

/* Gives each letter its place in the box of its row, whose corner is that of the head so far. */
static void settle_rows(sheet *s) {
    const tit_joined *j = s->joined;
    for (uint32_t round = 0; round < 2U; ++round) { /* the heads themselves come last */
        for (uint32_t i = 0; i < s->matches->piece_count; ++i) {
            const uint32_t head = j->heads[i];
            if (s->matches->pieces[i].sheet == TIT_LETTERS && (head == i) == (round == 1U)) {
                s->corners[i].x = s->corners[head].x + j->offsets[i].x;
                s->corners[i].y = s->corners[head].y + j->offsets[i].y;
            }
        }
    }
}

/* Gives the pieces of the sheet's kind their places, tall ones first. More than 65,535 rows count as that many. */
static bool arrange(sheet *s) {
    const uint32_t count = s->matches->piece_count;
    uint64_t *keys = tit_new((2U * (size_t)count + 1U) * sizeof *keys);
    if (keys == NULL) {
        return false;
    }
    s->width = 0;
    s->height = 0;
    s->classes = 0;
    uint32_t own = 0;
    uint32_t limit = (s->kind == TIT_LETTERS) ? TIT_LETTER_WIDTH : TIT_PHOTO_WIDTH;
    uint64_t area = 0;
    uint32_t widest = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (has_own_place(s, i)) {
            const tit_spot size = size_of(s, i);
            const uint64_t depth = UINT16_MAX - ((size.y < UINT16_MAX) ? size.y : UINT16_MAX);
            keys[own++] = ((uint64_t)s->matches->pieces[i].pixel_class << 16U | depth) << 32U | i;
            widest = (size.x > widest) ? size.x : widest;
            area += (uint64_t)size.x * size.y;
        }
    }
    /* Beside pieces that a slice cut off a photograph there would be scraps at best, and much that is empty. */
    const bool is_column = s->is_part && s->kind == TIT_PHOTOS && widest > TIT_PHOTO_WIDTH / 2;
    limit = (is_column || widest > limit) ? widest : limit;
    limit = (area / TALL > limit) ? (uint32_t)(area / TALL) : limit;
    tit_sort_keys(keys, keys + count, own, 32U, 52U);
    bool ok = true;
    if (s->kind == TIT_PHOTOS && own > 0U && own <= MOST_PACKED) {
        ok = fill_densely(s, keys, own, limit);
    } else {
        fill_shelves(s, keys, own, limit);
        const bool is_sparse = (uint64_t)s->width * s->height * DENSE_FILL > area * DENSE_SHEET;
        if (s->kind == TIT_LETTERS && own <= MOST_PACKED && is_sparse) {
            ok = fill_classes_densely(s, keys, own, limit);
        }
    }
    s->stretches[s->classes] = (tit_stretch){.end = s->height, .pixel_class = s->classes};
    s->classes += 1U;
    ok = ok && (s->kind == TIT_LETTERS || note_own(s, keys, own));
    tit_drop(keys);
    if (ok && s->kind == TIT_LETTERS) {
        settle_rows(s);
    }
    return ok;
}

/*
 * A border between groups cuts letters, and hides from each side what the other holds. A low sheet has none. On higher
 * ones, whose small groups readers take many at once, letters stay clear of them unless it takes too many rows.
 */
static bool arrange_letters(sheet *s) {
    bool ok = arrange(s);
    const uint32_t rows = s->height;
    if (ok && rows > LOW_SHEET) {
        s->grid = TIT_LETTER_GROUP;
        ok = arrange(s);
    }
    if (ok && s->height > rows + rows / LINE_ROWS) {
        s->grid = 0;
        ok = arrange(s);
    }
    return ok;
}

/* Copies pieces to their places as they are, some rows of the sheet at a time. */
typedef struct cell_placer {
    const sheet *s;
    uint32_t *cells;
} cell_placer;

/* A row of a piece, whose colours are those of the picture where it is a region. */
static void place_row(const tit_words *words, const tit_piece *p, uint32_t y, uint32_t *to) {
    const tit_word *w = &words->words[p->word];
    if (w->region != 0U) {
        const uint32_t name = (words->view->deep != NULL) ? TIT_COLOUR_CELL : 0U;
        tit_load_pixels(words->view, w->x + p->x, w->y + p->y + y, p->width, to);
        for (uint32_t x = 0; x < p->width; ++x) {
            to[x] = tit_spread_pixel(to[x]) | name;
        }
        return;
    }
    const uint32_t *from = tit_piece_cells(words, p, y);
    for (uint32_t x = 0; x < p->width; ++x) {
        to[x] = words->view->is_swapped ? tit_swap_cell(from[x]) : from[x];
    }
}

static void place_rows(void *context, uint32_t worker, uint32_t index) {
    cell_placer *w = context;
    (void)worker;
    const sheet *s = w->s;
    const uint32_t first = index * ROWS_AT_ONCE;
    const uint32_t end = first + ROWS_AT_ONCE;
    for (uint32_t i = 0; i < s->own_count; ++i) {
        const tit_piece *p = &s->own[i].piece;
        const tit_spot corner = s->own[i].corner;
        const uint32_t top = corner.y;
        if (top >= end || top + p->height <= first) {
            continue;
        }
        const uint32_t last = (top + p->height < end) ? top + p->height : end;
        for (uint32_t y = (top > first) ? top : first; y < last; ++y) {
            place_row(s->words, p, y - top, w->cells + (size_t)y * s->width + corner.x);
        }
    }
}

static uint32_t *place_cells(const sheet *s, tit_pool *pool) {
    cell_placer w = {.s = s, .cells = tit_new_zeroed((size_t)s->width * s->height, sizeof *w.cells)};
    if (w.cells != NULL) {
        tit_pool_run(pool, (s->height + ROWS_AT_ONCE - 1U) / ROWS_AT_ONCE, place_rows, &w);
    }
    return w.cells;
}

/* The same with places in the palette, chunk by chunk. */
typedef struct ink_placer {
    const sheet *s;
    const tit_pieces *pieces;
    const tit_ink_palette *palette;
    uint16_t *places;
    _Atomic bool failed;
} ink_placer;

static void place_chunk(void *context, uint32_t worker, uint32_t index) {
    ink_placer *w = context;
    (void)worker;
    const sheet *s = w->s;
    const tit_chunk *chunk = &w->pieces->chunks[index];
    uint16_t *place_of = tit_new((size_t)chunk->colours.count * s->classes * sizeof *place_of);
    if (place_of == NULL) {
        atomic_store(&w->failed, true);
        return;
    }
    for (uint32_t c = 0; c < s->classes; ++c) {
        const uint32_t *all = w->palette->places + (size_t)c * w->pieces->colours.count;
        for (uint32_t i = 0; i < chunk->colours.count; ++i) {
            place_of[(size_t)c * chunk->colours.count + i] = (uint16_t)all[chunk->numbers[i]];
        }
    }
    for (uint32_t i = chunk->first; i < chunk->end; ++i) {
        const tit_span *span = &w->pieces->spans[i];
        const tit_piece *p = &s->matches->pieces[span->piece];
        if (p->sheet != s->kind) {
            continue;
        }
        const uint16_t *own = place_of + (size_t)p->pixel_class * chunk->colours.count;
        const uint32_t *pixel = w->pieces->pixels + span->pixels;
        const tit_spot corner = s->corners[span->piece];
        for (uint32_t row = 0; row < span->rows; ++row, pixel += p->width) {
            uint16_t *to = w->places + (size_t)(corner.y + span->y + row) * s->width + corner.x;
            for (uint32_t x = 0; x < p->width; ++x) {
                to[x] = own[pixel[x]];
            }
        }
    }
    tit_drop(place_of);
}

static uint16_t *place_inks(const sheet *s, tit_pool *pool, const tit_pieces *pieces, const tit_ink_palette *palette) {
    ink_placer w = {.s = s, .pieces = pieces, .palette = palette};
    w.places = tit_new((size_t)s->width * s->height * sizeof *w.places);
    if (w.places == NULL) {
        return NULL;
    }
    uint32_t y = 0;
    for (uint32_t i = 0; i < s->classes; ++i) {
        const uint16_t start = (uint16_t)palette->starts[s->stretches[i].pixel_class];
        for (size_t at = (size_t)y * s->width; at < (size_t)s->stretches[i].end * s->width; ++at) {
            w.places[at] = start;
        }
        y = s->stretches[i].end;
    }
    tit_pool_run(pool, pieces->chunk_count, place_chunk, &w);
    if (atomic_load(&w.failed)) {
        tit_drop(w.places);
        return NULL;
    }
    return w.places;
}

/* What the pixels of a piece take, in sixteenths of a bit: as places in a palette, or as changes. */
typedef struct piece_costs {
    uint64_t as_places;
    uint64_t as_changes;
    uint32_t next; /* the span behind the last one of the piece */
} piece_costs;

static piece_costs cost_of_piece(const tit_pieces *pieces, const uint16_t *cost_of_number, uint32_t first) {
    piece_costs costs = {.next = first};
    for (; costs.next < pieces->span_count && pieces->spans[costs.next].piece == pieces->spans[first].piece;
         ++costs.next) {
        const tit_span *s = &pieces->spans[costs.next];
        costs.as_changes += s->changes;
        for (uint32_t t = 0; t < s->tally_count; ++t) {
            const tit_tally tally = pieces->tallies[s->tallies + t];
            costs.as_places += (uint64_t)cost_of_number[tally.number] * tally.uses;
        }
    }
    return costs;
}

/*
 * Moves pieces that are more like photographs to the sheet for them: those whose colours would make the palette grow by
 * more bits than the changes between their pixels cost there. weight says how costly changes are taken to be, in
 * tenths; with 0 all pieces are moved, as for a palette with too many colours.
 */
static bool sort_pieces(const tit_pieces *pieces, tit_matches *matches, uint32_t weight) {
    enum {
        COLOUR_BITS = 18, /* of a colour in the palette */
        SHEET_BITS = 4000, /* of a sheet that would be there for these pieces alone */
        MIN_PIXELS = 64,
    };
    const uint32_t colours = pieces->colours.count;
    uint16_t *cost_of_number = tit_new(colours * sizeof *cost_of_number);
    uint32_t *moves = tit_new((pieces->span_count + 1U) * sizeof *moves);
    if (cost_of_number == NULL || moves == NULL) {
        tit_drop(cost_of_number);
        tit_drop(moves);
        return false;
    }
    uint32_t total = 1;
    for (uint32_t i = 1; i < colours; ++i) {
        total += pieces->colours.uses[i];
    }
    const float log_total = tit_log2(total);
    cost_of_number[0] = 0;
    for (uint32_t i = 1; i < colours; ++i) {
        /* A share of the colour's own bits, and more than half of what a number takes that nothing helps to guess. */
        const uint32_t uses = pieces->colours.uses[i];
        const float bits = 1.5F + 0.5F * (log_total - tit_log2(uses)) + (float)COLOUR_BITS / (float)uses;
        cost_of_number[i] = (uint16_t)(16.0F * bits);
    }
    bool has_photos = false;
    for (uint32_t i = 0; i < matches->piece_count; ++i) {
        has_photos = has_photos || matches->pieces[i].sheet == TIT_PHOTOS;
    }
    uint64_t sum = 0;
    uint32_t count = 0;
    for (uint32_t i = 0; i < pieces->span_count;) {
        const uint32_t index = pieces->spans[i].piece;
        const tit_piece *piece = &matches->pieces[index];
        const piece_costs costs = cost_of_piece(pieces, cost_of_number, i);
        const uint64_t as_changes = costs.as_changes * weight / 10U;
        i = costs.next;
        if (piece->sheet == TIT_LETTERS && (weight == 0U || (size_t)piece->width * piece->height >= MIN_PIXELS) &&
            as_changes < costs.as_places) {
            moves[count++] = index;
            sum += costs.as_places - as_changes;
        }
    }
    for (uint32_t i = 0; i < count && (has_photos || sum > SHEET_BITS * 16U); ++i) {
        matches->pieces[moves[i]].sheet = TIT_PHOTOS;
    }
    tit_drop(cost_of_number);
    tit_drop(moves);
    return true;
}

/* Sorts the places of a cut, which mostly come nearly in order. scratch has room for as many. */
static void sort_places(uint64_t *keys, uint64_t *scratch, uint32_t count) {
    size_t moves = 4U * (size_t)count; /* more take longer than to sort them without a look at their order */
    for (uint32_t i = 1; i < count; ++i) {
        const uint64_t key = keys[i];
        uint32_t at = i;
        for (; at > 0U && keys[at - 1U] > key && moves > 0U; --at, --moves) {
            keys[at] = keys[at - 1U];
        }
        keys[at] = key;
        if (moves == 0U) {
            tit_sort_keys(keys, scratch, count, 0U, 64U);
            return;
        }
    }
}

/* Lists the cuts that are used, with the places of each from top to bottom and left to right. */
static bool list_patches(const tit_joined *j, const tit_spot *corners, tit_patch *list, uint32_t *count,
                         tit_spot *spots) {
    uint64_t *keys = tit_new((2U * (size_t)j->place_count + 1U) * sizeof *keys);
    uint32_t *numbers = tit_new((j->cut_count + 1U) * sizeof *numbers);
    if (keys == NULL || numbers == NULL) {
        tit_drop(keys);
        tit_drop(numbers);
        return false;
    }
    uint32_t first = 0;
    *count = 0;
    for (uint32_t i = 0; i < j->cut_count; ++i) {
        const tit_cut *cut = &j->cuts[i];
        numbers[i] = *count;
        if (cut->uses > 0U) {
            list[(*count)++] = (tit_patch){
                .slot = j->matches->pieces[cut->piece].sheet,
                .x = corners[cut->piece].x + cut->x,
                .y = corners[cut->piece].y + cut->y,
                .width = cut->width,
                .height = cut->height,
                .first = first,
            };
            first += cut->uses;
        }
    }
    for (uint32_t i = 0; i < j->place_count; ++i) {
        const tit_place *place = &j->places[i];
        tit_patch *p = &list[numbers[place->cut]];
        keys[p->first + p->count++] = (uint64_t)place->y << 32U | place->x;
    }
    for (uint32_t i = 0; i < *count; ++i) {
        sort_places(keys + list[i].first, keys + j->place_count, list[i].count);
    }
    for (uint32_t i = 0; i < j->place_count; ++i) {
        spots[i] = (tit_spot){.x = (uint32_t)keys[i], .y = (uint32_t)(keys[i] >> 32U)};
    }
    tit_drop(keys);
    tit_drop(numbers);
    return true;
}

/* Codes pixels that are often repeated with a tree that is learned from them, and others as a photograph. */
static bool code_photos(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim) {
    bool fits = false;
    if (!tit_learned_groups_code(photo, pool, pixels, group_dim, &fits)) {
        return false;
    }
    return fits || tit_photo_code(photo, pool, pixels, group_dim);
}

static bool add_photos(tit_file *file, tit_pool *pool, const tit_frame *frame, const uint32_t *cells,
                       const tit_deep *deep) {
    if (deep != NULL) {
        return tit_add_deep_photo(file, pool, &(tit_deep_photo){.frame = *frame, .deep = deep, .cells = cells});
    }
    const uint32_t **rows = tit_new(frame->height * sizeof *rows);
    if (rows == NULL) {
        return false;
    }
    for (uint32_t y = 0; y < frame->height; ++y) {
        rows[y] = cells + (size_t)y * frame->width;
    }
    const tit_pixels pixels = {
        .cells = rows,
        .width = frame->width,
        .height = frame->height,
        .has_alpha = frame->has_alpha,
    };
    tit_photo photo = {0};
    tit_frame whole = *frame;
    whole.group_dim = tit_photo_group_dim(&pixels);
    bool ok = code_photos(&photo, pool, &pixels, whole.group_dim);
    tit_drop(rows);
    if (ok) {
        whole.shared = photo.shared;
        whole.groups = photo.groups;
        ok = tit_add_frame(file, &whole);
    }
    return ok;
}

/* Adds the sheet of letters from pieces that are numbered. */
static bool add_letters(tit_file *file, tit_pool *pool, const sheet *s, const tit_frame *frame,
                        const tit_pieces *pieces, const tit_ink_palette *palette) {
    uint16_t *places = place_inks(s, pool, pieces, palette);
    const tit_letters letters = {
        .frame = *frame,
        .places = places,
        .palette = palette->values,
        .colours = palette->count,
        .starts = palette->starts,
        .stretches = (s->classes > 1U) ? s->stretches : NULL,
        .classes = s->classes,
    };
    const bool ok = places != NULL && tit_add_letters(file, pool, &letters);
    tit_drop(places);
    return ok;
}

static uint32_t group_dim_of(const sheet *s) {
    if (s->kind != TIT_LETTERS) {
        return tit_drawing_group_dim(s->width, s->height);
    }
    return (s->height <= LOW_SHEET) ? TIT_LETTER_WIDTH : TIT_LETTER_GROUP;
}

/* The sheets with what they are made of. Each is written as soon as all is known that it needs. */
typedef struct sheet_work {
    tit_pool *pool;
    const tit_words *words;
    tit_matches *matches;
    tit_matcher *matcher;
    tit_joined joined;
    tit_pieces pieces; /* of the sheet of letters */
    tit_ink_palette palette;
    sheet sheets[TIT_SHEETS];
    tit_file frames[TIT_SHEETS];
    tit_bits *patches;
    bool has_alpha;
    bool may_recut; /* the photographs, which then wait for all else */
    _Atomic uint32_t to_come; /* of what letters need: their palette, the photographs and the words */
    _Atomic bool failed;
} sheet_work;

/* Whether a sheet is nothing but an opaque part of the picture, and which one. */
static bool is_part_of_picture(const sheet_work *w, const sheet *s, tit_view *part) {
    const placed_piece *only = &s->own[0];
    const tit_view *v = w->words->view;
    if (s->own_count != 1U || w->has_alpha || v->deep != NULL || w->words->words[only->piece.word].region == 0U) {
        return false;
    }
    const tit_word *word = &w->words->words[only->piece.word];
    *part = *v;
    part->pixels += (word->y + only->piece.y) * v->stride + (size_t)(word->x + only->piece.x) * v->bytes;
    part->width = s->width;
    part->height = s->height;
    return true;
}

/* Writes a sheet of drawings. What is part of the picture is read there, and all else from cells, which the caller drops. */
static bool put_drawings(sheet_work *w, const sheet *s, const tit_frame *frame, uint32_t **cells, bool *fits) {
    tit_view part;
    const bool is_part = is_part_of_picture(w, s, &part);
    *cells = is_part ? NULL : place_cells(s, w->pool);
    if (!is_part && *cells == NULL) {
        return false;
    }
    const tit_drawing drawing = {
        .frame = *frame,
        .cells = *cells,
        .view = is_part ? &part : NULL,
        .deep = is_part ? NULL : w->words->view->deep,
        .area = w->matches->map_area,
    };
    return tit_add_drawing(&w->frames[s->kind], w->pool, &drawing, fits);
}

static bool put_sheet(sheet_work *w, uint32_t kind) {
    const sheet *s = &w->sheets[kind];
    if (s->width == 0U) {
        return true;
    }
    const tit_frame frame = {
        .kind = TIT_FRAME_SHEET,
        .width = s->width,
        .height = s->height,
        .group_dim = group_dim_of(s),
        .slot = kind,
        .has_alpha = w->has_alpha,
        .is_grey = w->words->view->format->is_grey,
    };
    if (kind == TIT_LETTERS) {
        return add_letters(&w->frames[kind], w->pool, s, &frame, &w->pieces, &w->palette);
    }
    uint32_t *cells = NULL;
    bool fits = false;
    bool ok = kind != TIT_MAPS || put_drawings(w, s, &frame, &cells, &fits);
    if (ok && !fits) {
        cells = (cells == NULL) ? place_cells(s, w->pool) : cells;
        ok = cells != NULL && add_photos(&w->frames[kind], w->pool, &frame, cells, w->words->view->deep);
    }
    tit_drop(cells);
    return ok;
}

static bool put_patches(sheet_work *w) {
    const tit_joined *j = &w->joined;
    tit_patch *list = tit_new((j->cut_count + 1U) * sizeof *list);
    tit_spot *spots = tit_new((j->place_count + 1U) * sizeof *spots);
    uint32_t count = 0;
    const bool ok = list != NULL && spots != NULL && list_patches(j, w->sheets[0].corners, list, &count, spots) &&
                    tit_put_patches(w->patches, w->pool, list, count, spots,
                                    w->has_alpha ? TIT_PATCH_KEEP_ALPHA : TIT_PATCH_NO_ALPHA);
    tit_drop(list);
    tit_drop(spots);
    return ok;
}

static void note(sheet_work *w, bool ok) {
    if (!ok) {
        atomic_store(&w->failed, true);
    }
}

/* The pixels of a sheet with all pieces of a kind when these are cut every so many rows. False when memory runs out. */
static bool measure_recut(const tit_matches *m, tit_sheet_kind kind, uint32_t rows, uint64_t *pixels) {
    uint32_t count = 0;
    *pixels = UINT64_MAX;
    for (uint32_t i = 0; i < m->piece_count; ++i) {
        count += (m->pieces[i].sheet == kind) ? (m->pieces[i].height - 1U) / rows + 1U : 0U;
        if (count > MOST_PACKED) {
            return true;
        }
    }
    uint64_t *keys = tit_new((2U * (size_t)count + 1U) * sizeof *keys);
    tit_box *boxes = tit_new((count + 1U) * sizeof *boxes);
    bool ok = keys != NULL && boxes != NULL;
    uint32_t limit = TIT_PHOTO_WIDTH;
    uint32_t at = 0;
    for (uint32_t i = 0; ok && i < m->piece_count; ++i) {
        const tit_piece *p = &m->pieces[i];
        for (uint32_t y = 0; p->sheet == kind && y < p->height; y += rows) {
            const uint32_t height = (p->height - y < rows) ? p->height - y : rows;
            keys[at++] = (uint64_t)(rows - height) << 32U | p->width;
            limit = (p->width > limit) ? p->width : limit;
        }
    }
    if (ok) {
        tit_sort_keys(keys, keys + count, count, 32U, 52U);
        for (uint32_t i = 0; i < count; ++i) {
            boxes[i] = (tit_box){.width = (uint32_t)keys[i], .height = rows - (uint32_t)(keys[i] >> 32U)};
        }
        ok = tit_pack_boxes(boxes, count, &(tit_packing){.limit = limit});
    }
    uint64_t width = 0;
    uint64_t height = 0;
    for (uint32_t i = 0; ok && i < count; ++i) {
        width = (boxes[i].x + boxes[i].width > width) ? boxes[i].x + boxes[i].width : width;
        height = (boxes[i].y + boxes[i].height > height) ? boxes[i].y + boxes[i].height : height;
    }
    *pixels = width * height;
    tit_drop(keys);
    tit_drop(boxes);
    return ok;
}

/* Whether a few tall pieces leave much of the sheet for photographs empty. */
static bool is_sparse(const sheet_work *w) {
    const sheet *s = &w->sheets[TIT_PHOTOS];
    const uint64_t now = (uint64_t)s->width * s->height;
    uint64_t area = 0;
    for (uint32_t i = 0; i < s->own_count; ++i) {
        area += (uint64_t)s->own[i].piece.width * s->own[i].piece.height;
    }
    return now >= LEAST_RECUT && now * SPARSE_FILL > area * SPARSE_SHEET;
}

/* Cuts the pieces of such a sheet, if this saves enough. */
static bool cut_tall_pieces(sheet_work *w) {
    sheet *s = &w->sheets[TIT_PHOTOS];
    const uint64_t now = (uint64_t)s->width * s->height;
    enum { MOST_ROWS = 128, LEAST_ROWS = 16, LEAST_SAVED = 5 /* one pixel in so many */ };
    uint32_t best = 0;
    uint64_t least = now - now / LEAST_SAVED;
    for (uint32_t rows = MOST_ROWS; rows >= LEAST_ROWS; rows /= 2U) {
        uint64_t pixels = 0;
        if (rows >= s->height) {
            continue;
        }
        if (!measure_recut(w->matches, TIT_PHOTOS, rows, &pixels)) {
            return false;
        }
        const uint64_t places = tit_recut_places(w->matches, TIT_PHOTOS, rows) * PLACE_PIXELS;
        if (pixels < least && places < least - pixels) {
            least = pixels + places;
            best = rows;
        }
    }
    if (best == 0U) {
        return true;
    }
    if (!tit_recut(w->matches, TIT_PHOTOS, best)) {
        return false;
    }
    tit_spot *corners = tit_resize(s->corners, (w->matches->piece_count + 1U) * sizeof *corners);
    if (corners == NULL) {
        return false;
    }
    for (uint32_t kind = 0; kind < TIT_SHEETS; ++kind) {
        w->sheets[kind].corners = corners;
    }
    return arrange(s);
}

/* What is written on its own: each sheet, and */
enum {
    PATCHES = TIT_SHEETS,
    LETTERS_AND_PATCHES, /* which need the places of all else */
};

static void put_part(sheet_work *w, uint32_t part);

/* Two parts that are written side by side. */
typedef struct two_parts {
    sheet_work *w;
    uint32_t parts[2];
} two_parts;

static void put_one_of_two(void *context, uint32_t worker, uint32_t index) {
    const two_parts *p = context;
    (void)worker;
    put_part(p->w, p->parts[index]);
}

/* Joins the letters, now that all places are known and no piece changes any more, and writes their sheet. */
static bool put_letters_and_patches(sheet_work *w) {
    two_parts parts = {.w = w, .parts = {TIT_LETTERS, PATCHES}};
    const bool ok = tit_join_letters(&w->joined, w->matches) && arrange_letters(&w->sheets[TIT_LETTERS]);
    if (ok) {
        tit_pool_run(w->pool, 2U, put_one_of_two, &parts);
    }
    return ok;
}

static void put_part(sheet_work *w, uint32_t part) {
    note(w, (part == LETTERS_AND_PATCHES) ? put_letters_and_patches(w)
            : (part == PATCHES)           ? put_patches(w)
                                          : put_sheet(w, part));
}

/* Writes the letters and the patches if nothing else that they need is missing, and beside them the photographs. */
static void go_on(sheet_work *w, bool has_photos) {
    two_parts parts = {.w = w};
    uint32_t count = 0;
    if (has_photos) {
        parts.parts[count++] = TIT_PHOTOS;
    }
    if (atomic_fetch_sub(&w->to_come, 1U) == 1U && !w->may_recut) {
        parts.parts[count++] = LETTERS_AND_PATCHES;
    }
    tit_pool_run(w->pool, count, put_one_of_two, &parts);
}

/* Whether the palette of the letters may have too many colours, as far as their uses tell. */
static bool may_overflow(const tit_pieces *pieces) {
    uint64_t most = TIT_MAX_CLASSES;
    for (uint32_t i = 1; i < pieces->colours.count; ++i) { /* each stands in no more classes than it has uses */
        const uint32_t uses = pieces->colours.uses[i];
        most += (uses < TIT_MAX_CLASSES) ? uses : TIT_MAX_CLASSES;
    }
    return most >= MAX_COLOURS;
}

/* Lays out the palette of the letters, which readers want to be small enough: else more pieces become photographs. */
static bool lay_out_letters(sheet_work *w) {
    const tit_frame frame = {.has_alpha = w->has_alpha, .is_grey = w->words->view->format->is_grey};
    bool ok = true;
    for (uint32_t weight = FIRST_WEIGHT; ok;) {
        tit_inks inks = {0};
        ok = tit_class_inks(&inks, &w->pieces, w->matches, TIT_LETTERS, TIT_MAX_CLASSES) &&
             tit_lay_out_inks(&w->palette, w->pool, &inks, &w->pieces, &frame);
        tit_free_inks(&inks);
        if (!ok || w->palette.count < MAX_COLOURS || weight == 0U) {
            break;
        }
        tit_free_ink_palette(&w->palette);
        w->palette = (tit_ink_palette){0};
        weight /= 2U;
        ok = sort_pieces(&w->pieces, w->matches, weight);
    }
    return ok;
}

/* Gives the photographs their places and writes them, or lays out the palette of the letters. */
static void arrange_part(void *context, uint32_t worker, uint32_t index) {
    sheet_work *w = context;
    (void)worker;
    const bool is_photos = index == 0U;
    const bool ok = is_photos ? arrange(&w->sheets[TIT_PHOTOS]) : w->palette.values != NULL || lay_out_letters(w);
    note(w, ok);
    if (!ok) {
        return;
    }
    if (is_photos) {
        w->may_recut = w->matcher != NULL && is_sparse(w);
    }
    go_on(w, is_photos && !w->may_recut);
}

enum {
    PIECES_JOB, /* letters and photographs, which have to be told apart */
    WORDS_JOB,
    DRAWINGS_JOB,
    JOBS,
};

static void do_job(void *context, uint32_t worker, uint32_t index) {
    sheet_work *w = context;
    (void)worker;
    if (index == DRAWINGS_JOB) {
        put_part(w, TIT_MAPS);
    } else if (index == WORDS_JOB) {
        const bool ok = w->matcher == NULL || tit_place_words(w->matcher, w->pool);
        note(w, ok);
        if (ok) {
            go_on(w, false);
        }
    } else {
        const bool ok = tit_read_pieces(&w->pieces, w->pool, w->words, w->matches) &&
                        sort_pieces(&w->pieces, w->matches, FIRST_WEIGHT) &&
                        (!may_overflow(&w->pieces) || lay_out_letters(w));
        note(w, ok);
        if (ok) { /* from here on no piece changes its sheet */
            tit_pool_run(w->pool, 2U, arrange_part, w);
        }
    }
}

bool tit_add_sheets(tit_file *file, tit_bits *patches, tit_pool *pool, const tit_words *words, tit_matches *matches,
                    tit_matcher *matcher, bool has_alpha) {
    tit_spot *corners = tit_new((matches->piece_count + 1U) * sizeof *corners);
    sheet_work w = {.pool = pool,
                    .words = words,
                    .matches = matches,
                    .matcher = matcher,
                    .patches = patches,
                    .has_alpha = has_alpha};
    atomic_store(&w.to_come, 3U);
    for (uint32_t kind = 0; kind < TIT_SHEETS; ++kind) {
        w.sheets[kind] = (sheet){.words = words,
                                 .matches = matches,
                                 .joined = &w.joined,
                                 .kind = (tit_sheet_kind)kind,
                                 .is_part = matcher == NULL,
                                 .corners = corners};
    }
    bool ok = corners != NULL && arrange(&w.sheets[TIT_MAPS]);
    if (ok) {
        tit_pool_run(pool, JOBS, do_job, &w);
        ok = !atomic_load(&w.failed);
    }
    if (ok && w.may_recut) {
        two_parts parts = {.w = &w, .parts = {TIT_PHOTOS, LETTERS_AND_PATCHES}};
        ok = cut_tall_pieces(&w);
        corners = w.sheets[0].corners;
        if (ok) {
            tit_pool_run(pool, 2U, put_one_of_two, &parts);
            ok = !atomic_load(&w.failed);
        }
    }
    for (uint32_t kind = 0; kind < TIT_SHEETS; ++kind) {
        const tit_file *frame = &w.frames[kind];
        file->is_wide = file->is_wide || frame->is_wide;
        file->is_refused = file->is_refused || frame->is_refused;
        file->longest_side = (frame->longest_side > file->longest_side) ? frame->longest_side : file->longest_side;
        file->pixels += frame->pixels;
        ok = ok && tit_add_parts(file, frame->parts, frame->count);
    }
    tit_free_pieces(&w.pieces);
    tit_free_ink_palette(&w.palette);
    for (uint32_t kind = 0; kind < TIT_SHEETS; ++kind) {
        tit_drop(w.sheets[kind].own);
    }
    tit_free_joined(&w.joined);
    tit_drop(corners);
    return ok;
}
