#include "record_moves.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"

enum {
    MOST_SHIFTS = 3,
    LEAST_VOTES = 24, /* parts of rows that have to have moved alike */
    LEAST_AREA = 1024, /* pixels of a rectangle that is worth its place in the list */
    MOST_MOVES = 256,
    SAMPLE_STEP = 7,
    NEAR_ROWS = 4, /* gaps this near to each other are one */
    WINDOW = 8, /* pixels of a row by which a place is known again */
    LEAST_CHANGES = 4, /* between the pixels of a window that is not found everywhere */
    MOST_PROBES = 1024,
    PROBE_TABLE = 1 << 13, /* a power of two */
    LEAST_FOUND = 12, /* windows that have to have moved alike */
    LEAST_OPEN = 128, /* parts of rows, from which on they are looked for in all directions */
    OPEN_SHARE = 8, /* that they make up at least of all that have changed: less is most likely new */
    REACH = 256, /* pixels around the change in which they are looked for */
    TABLE_FILL = 2, /* places for each entry, at least */
};

#define AMBIGUOUS UINT32_MAX /* the row of what comes in more than one */

/* Pixels that something has moved to the right and down by. */
typedef struct tit_shift {
    int32_t x;
    int32_t y;
} tit_shift;

/* A rectangle that may still grow downwards. */
typedef struct growing {
    tit_move move; /* in strips from left to right, and in rows */
    tit_shift shift;
} growing;

/* A window of the new picture, or a direction and how many of these have moved in it. */
typedef struct probe {
    uint64_t key; /* 0 for a free place */
    uint32_t x;
    uint32_t y;
    uint32_t count;
} probe;

typedef struct entry {
    uint64_t key;
    uint32_t row;
} entry;

struct tit_move_finder {
    uint32_t width;
    uint32_t height;
    uint32_t strips;
    uint64_t *now; /* a hash for each strip of each row */
    uint64_t *before;
    bool knows_before;
    uint8_t *covered; /* strips of the row that is being looked at */
    growing *active;
    entry *table;
    uint32_t table_size; /* a power of two */
    uint32_t *votes; /* for each shift along columns */
    probe *probes;
    probe *directions;
    uint64_t *anchors; /* for each strip of a row, a bit for each pixel */
    uint32_t *open; /* for each row, how many strips nothing explains */
    bool has_avx2;
    const uint32_t *now_pixels;
    const uint32_t *before_pixels;
    tit_gaps gaps; /* items count pixels from the left and rows from the top */
};

static uint32_t strip_width(const tit_move_finder *f, uint32_t strip) {
    const uint32_t left = f->width - strip * TIT_STRIP;
    return (left < TIT_STRIP) ? left : TIT_STRIP;
}

/* Four sums side by side, which a processor can work on at once. */
static uint64_t hash_pixels(const uint32_t *pixels, uint32_t count) {
    enum { SUMS = 4, AT_ONCE = 8 };
    static const uint64_t factors[SUMS] = {UINT64_C(0xD6E8FEB86659FD93), UINT64_C(0xA0761D6478BD642F),
                                           UINT64_C(0xE7037ED1A0B428DB), UINT64_C(0x8EBC6AF09C88C6E3)};
    uint64_t sums[SUMS] = {1U, 2U, 3U, 4U};
    uint32_t i = 0;
    for (; i + AT_ONCE <= count; i += AT_ONCE) {
        uint64_t words[SUMS];
        memcpy(words, pixels + i, sizeof words);
        for (uint32_t k = 0; k < SUMS; ++k) {
            sums[k] = (sums[k] ^ words[k]) * factors[k];
            sums[k] ^= sums[k] >> 32U;
        }
    }
    for (; i < count; ++i) {
        sums[0] = (sums[0] ^ pixels[i]) * factors[0];
        sums[0] ^= sums[0] >> 32U;
    }
    uint64_t h = 0;
    for (uint32_t k = 0; k < SUMS; ++k) {
        h = (h ^ sums[k]) * factors[k];
        h ^= h >> 32U;
    }
    return h;
}

tit_move_finder *tit_move_finder_open(uint32_t width, uint32_t height) {
    tit_move_finder *f = tit_new_zeroed(1U, sizeof *f);
    if (f == NULL) {
        return NULL;
    }
    f->width = width;
    f->height = height;
    f->strips = (width + TIT_STRIP - 1U) / TIT_STRIP;
    const size_t cells = (size_t)f->strips * height;
    f->table_size = 1024U;
    while (f->table_size < (1U << 24U) && f->table_size < cells * TABLE_FILL) {
        f->table_size *= 2U;
    }
    f->now = tit_new(cells * sizeof *f->now);
    f->before = tit_new(cells * sizeof *f->before);
    f->covered = tit_new(f->strips);
    f->active = tit_new(f->strips * sizeof *f->active);
    f->table = tit_new(f->table_size * sizeof *f->table);
    f->votes = tit_new(2U * (size_t)height * sizeof *f->votes);
    f->probes = tit_new(PROBE_TABLE * sizeof *f->probes);
    f->directions = tit_new(PROBE_TABLE * sizeof *f->directions);
    f->anchors = tit_new(f->strips * sizeof *f->anchors);
    f->open = tit_new(height * sizeof *f->open);
    f->has_avx2 = tit_cpu_has_avx2();
    if (f->anchors == NULL || f->open == NULL || f->probes == NULL || f->directions == NULL || f->now == NULL ||
        f->before == NULL || f->covered == NULL || f->active == NULL || f->table == NULL || f->votes == NULL) {
        tit_move_finder_close(f);
        return NULL;
    }
    return f;
}

void tit_move_finder_close(tit_move_finder *f) {
    if (f != NULL) {
        tit_drop(f->now);
        tit_drop(f->before);
        tit_drop(f->covered);
        tit_drop(f->active);
        tit_drop(f->table);
        tit_drop(f->votes);
        tit_drop(f->probes);
        tit_drop(f->directions);
        tit_drop(f->anchors);
        tit_drop(f->open);
        tit_drop(f);
    }
}

void tit_move_finder_forget(tit_move_finder *f) {
    f->knows_before = false;
}

void tit_move_finder_advance(tit_move_finder *f) {
    uint64_t *former = f->before;
    f->before = f->now;
    f->now = former;
}

/* Returns how many strips differ from what is at the same place. */
static uint64_t hash_pictures(tit_move_finder *f, const tit_screen *now, const tit_screen *before) {
    uint64_t changed = 0;
    for (uint32_t y = 0; y < f->height; ++y) {
        const uint32_t block = y / TIT_BLOCK_ROWS;
        uint64_t *now_row = f->now + (size_t)y * f->strips;
        uint64_t *before_row = f->before + (size_t)y * f->strips;
        const uint32_t *now_pixels = now->pixels + (size_t)y * f->width;
        const uint32_t *before_pixels = before->pixels + (size_t)y * f->width;
        if (f->knows_before && now->stamps[block] == before->stamps[block]) {
            memcpy(now_row, before_row, f->strips * sizeof *now_row);
            continue;
        }
        for (uint32_t s = 0; s < f->strips; ++s) {
            const uint32_t width = strip_width(f, s);
            const uint32_t *n = now_pixels + (size_t)s * TIT_STRIP;
            const uint32_t *b = before_pixels + (size_t)s * TIT_STRIP;
            if (!f->knows_before) {
                before_row[s] = hash_pixels(b, width);
            }
            if (memcmp(n, b, width * sizeof *n) == 0) {
                now_row[s] = before_row[s];
            } else {
                now_row[s] = hash_pixels(n, width);
                now_row[s] += (now_row[s] == before_row[s]) ? 1U : 0U; /* what differs never looks the same */
                changed += 1U;
            }
        }
    }
    f->knows_before = true;
    return changed;
}

static entry *find_entry(const tit_move_finder *f, uint64_t key) {
    uint32_t at = (uint32_t)(key >> 20U) & (f->table_size - 1U);
    while (f->table[at].key != 0U && f->table[at].key != key) {
        at = (at + 1U) & (f->table_size - 1U);
    }
    return &f->table[at];
}

/* Never 0, which stands for a free place in the table. */
static uint64_t key_of(uint64_t hash, uint32_t strip) {
    return (hash ^ (uint64_t)strip * UINT64_C(0x9E3779B97F4A7C15)) | 1U;
}

/* A strip that is like the one above it tells nothing about where it came from. */
static bool tells_place(const tit_move_finder *f, const uint64_t *hashes, uint32_t y, uint32_t s) {
    const uint64_t *cell = hashes + (size_t)y * f->strips + s;
    return y > 0U && *cell != *(cell - f->strips);
}

static void fill_table(tit_move_finder *f) {
    uint32_t used = 0;
    memset(f->table, 0, f->table_size * sizeof *f->table);
    for (uint32_t y = 0; y < f->height; ++y) {
        for (uint32_t s = 0; s < f->strips && used < f->table_size / TABLE_FILL; ++s) {
            if (!tells_place(f, f->before, y, s)) {
                continue;
            }
            const uint64_t key = key_of(f->before[(size_t)y * f->strips + s], s);
            entry *e = find_entry(f, key);
            used += (e->key == 0U) ? 1U : 0U;
            *e = (entry){.key = key, .row = (e->key == 0U) ? y : AMBIGUOUS};
        }
    }
}

static bool is_moved(const tit_move_finder *f, uint32_t y, uint32_t s, tit_shift shift) {
    const int64_t row = (int64_t)y - shift.y;
    if (row < 0 || row >= f->height) {
        return false;
    }
    if (shift.x == 0) {
        return f->now[(size_t)y * f->strips + s] == f->before[(size_t)row * f->strips + s];
    }
    const uint32_t width = strip_width(f, s);
    const int64_t column = (int64_t)s * TIT_STRIP - shift.x;
    return column >= 0 && column + width <= f->width &&
           memcmp(f->now_pixels + (size_t)y * f->width + (size_t)s * TIT_STRIP,
                  f->before_pixels + (size_t)row * f->width + (size_t)column, width * sizeof *f->now_pixels) == 0;
}

/* Whether nothing found so far explains a strip. */
static bool is_open(const tit_move_finder *f, uint32_t y, uint32_t s, const tit_shift *shifts, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (is_moved(f, y, s, shifts[i])) {
            return false;
        }
    }
    return true;
}

/* The shift that explains the most of what has changed and is not explained by those found before. */
static bool find_shift(tit_move_finder *f, tit_shift *shifts, uint32_t count) {
    memset(f->votes, 0, 2U * (size_t)f->height * sizeof *f->votes);
    for (uint32_t y = 0; y < f->height; ++y) {
        for (uint32_t s = 0; s < f->strips; ++s) {
            if (tells_place(f, f->now, y, s) && is_open(f, y, s, shifts, count)) {
                const entry *e = find_entry(f, key_of(f->now[(size_t)y * f->strips + s], s));
                if (e->key != 0U && e->row != AMBIGUOUS) {
                    f->votes[y + f->height - e->row] += 1U;
                }
            }
        }
    }
    uint32_t best = f->height;
    for (uint32_t i = 1; i < 2U * f->height; ++i) {
        best = (f->votes[i] > f->votes[best]) ? i : best;
    }
    shifts[count] = (tit_shift){.y = (int32_t)best - (int32_t)f->height};
    return best != f->height && f->votes[best] >= LEAST_VOTES;
}

static probe *find_probe(probe *table, uint64_t key) {
    uint32_t at = (uint32_t)(key * UINT64_C(0x9E3779B97F4A7C15) >> 40U) & (PROBE_TABLE - 1U);
    while (table[at].key != 0U && table[at].key != key) {
        at = (at + 1U) & (PROBE_TABLE - 1U);
    }
    return &table[at];
}

/* A window's pixels, of which there are few that differ at every place where one is looked for. */
static uint64_t hash_window(const uint32_t *pixels) {
    uint64_t h = 0;
    for (uint32_t i = 0; i < WINDOW; ++i) {
        h = (h ^ pixels[i]) * UINT64_C(0xD6E8FEB86659FD93);
        h ^= h >> 32U;
    }
    return h | UINT64_C(1) << 63U;
}

/*
 * Windows are only looked for where their first two pixels say so, which is so for one in eight of those that differ.
 * The bits of the result are pixels of a row, of which there have to be 65.
 */
static inline __attribute__((always_inline)) uint64_t find_anchors(const uint32_t *pixels) {
    enum { ANCHOR_BITS = 7, PIXELS = 64 };
    uint8_t is_anchor[PIXELS];
    uint64_t bits = 0;
    for (uint32_t i = 0; i < PIXELS; ++i) {
        const uint32_t both = pixels[i] ^ pixels[i + 1U];
        const uint32_t mixed = both ^ both >> 9U ^ both >> 18U ^ pixels[i] >> 3U;
        is_anchor[i] = (uint8_t)((uint32_t)(both != 0U) & (uint32_t)((mixed & ANCHOR_BITS) == 0U));
    }
    for (uint32_t i = 0; i < PIXELS; i += 8U) {
        uint64_t eight;
        memcpy(&eight, is_anchor + i, sizeof eight);
        bits |= (eight * UINT64_C(0x0102040810204080) >> 56U) << i;
    }
    return bits;
}

/* Those places of a row between two others from which a window starts, in words of 64. */
static inline __attribute__((always_inline)) void anchor_row(const uint32_t *row, uint32_t count, uint64_t *anchors) {
    for (uint32_t i = 0; i < count; ++i) {
        anchors[i] = find_anchors(row + (size_t)i * TIT_STRIP);
    }
}

#if TIT_X86
TIT_AVX2 static void anchor_row_avx2(const uint32_t *row, uint32_t count, uint64_t *anchors) {
    anchor_row(row, count, anchors);
}
#endif

static bool has_changes(const uint32_t *window) {
    uint32_t changes = 0;
    for (uint32_t i = 1; i < WINDOW; ++i) {
        changes += (window[i] != window[i - 1U]) ? 1U : 0U;
    }
    return changes >= LEAST_CHANGES;
}

/* Lists the anchors of a row that windows can start from. */
static void list_anchors(tit_move_finder *f, const uint32_t *row) {
    const uint32_t count = (f->width - WINDOW) / TIT_STRIP; /* the last pixels of a row do not matter much */
#if TIT_X86
    if (f->has_avx2) {
        anchor_row_avx2(row, count, f->anchors);
        return;
    }
#endif
    anchor_row(row, count, f->anchors);
}

/*
 * Takes windows out of the strips that nothing explains yet, spread over all of them. Gives the box around these. None
 * if there are fewer than least such strips.
 */
static uint32_t take_probes(tit_move_finder *f, const tit_shift *shifts, uint32_t count, uint64_t least,
                            titellus_rectangle *box) {
    uint32_t open = 0;
    uint32_t right = 0;
    uint32_t bottom = 0;
    *box = (titellus_rectangle){.left = f->strips, .top = f->height};
    for (uint32_t y = 0; y < f->height; ++y) {
        f->open[y] = 0;
        for (uint32_t s = 0; s < f->strips; ++s) {
            if (is_open(f, y, s, shifts, count)) {
                f->open[y] += 1U;
                box->left = (s < box->left) ? s : box->left;
                box->top = (y < box->top) ? y : box->top;
                right = (s + 1U > right) ? s + 1U : right;
                bottom = y + 1U;
            }
        }
        open += f->open[y];
    }
    if (open < LEAST_OPEN || open < least) {
        return 0U;
    }
    box->width = right - box->left;
    box->height = bottom - box->top;
    uint32_t taken = 0;
    uint32_t seen = 0; /* open strips in the rows so far, which may have taken their share of the windows */
    const uint32_t whole_strips = (f->width - WINDOW) / TIT_STRIP;
    for (uint32_t y = box->top; y < bottom; ++y) {
        if (f->open[y] == 0U) {
            continue;
        }
        seen += f->open[y];
        const uint32_t most = (uint32_t)((uint64_t)seen * MOST_PROBES / open);
        const uint32_t *row = f->now_pixels + (size_t)y * f->width;
        if (taken >= most) {
            continue;
        }
        list_anchors(f, row);
        for (uint32_t s = box->left; s < right && s < whole_strips && taken < most; ++s) {
            if (f->anchors[s] == 0U || !is_open(f, y, s, shifts, count)) {
                continue;
            }
            const uint32_t x = s * TIT_STRIP + (uint32_t)__builtin_ctzll(f->anchors[s]);
            if (has_changes(row + x)) {
                const uint64_t key = hash_window(row + x);
                probe *p = find_probe(f->probes, key);
                taken += (p->key == 0U) ? 1U : 0U;
                *p = (probe){.key = key, .x = x, .y = y};
            }
        }
    }
    return taken;
}

/*
 * Looks for the windows at every place around the change, and counts by how much they have moved. None if fewer strips
 * than least are open.
 */
static bool find_direction(tit_move_finder *f, tit_shift *shifts, uint32_t count, uint64_t least) {
    titellus_rectangle box;
    if (f->width < TIT_STRIP + WINDOW) {
        return false;
    }
    memset(f->probes, 0, PROBE_TABLE * sizeof *f->probes);
    memset(f->directions, 0, PROBE_TABLE * sizeof *f->directions);
    if (take_probes(f, shifts, count, least, &box) < LEAST_FOUND) {
        return false;
    }
    const uint32_t reach = REACH / TIT_STRIP;
    const uint32_t whole_strips = (f->width - WINDOW) / TIT_STRIP;
    const uint32_t left = (box.left > reach) ? box.left - reach : 0U;
    const uint32_t top = (box.top > REACH) ? box.top - REACH : 0U;
    const uint32_t right = (box.left + box.width + reach < whole_strips) ? box.left + box.width + reach : whole_strips;
    const uint32_t bottom = (f->height - box.top - box.height > REACH) ? box.top + box.height + REACH : f->height;
    uint32_t used = 0;
    probe best = {.count = 0};
    for (uint32_t y = top; y < bottom; ++y) {
        const uint32_t *row = f->before_pixels + (size_t)y * f->width;
        list_anchors(f, row);
        for (uint32_t s = left; s < right; ++s) {
            for (uint64_t bits = f->anchors[s]; bits != 0U; bits &= bits - 1U) {
                const uint32_t x = s * TIT_STRIP + (uint32_t)__builtin_ctzll(bits);
                const probe *p = find_probe(f->probes, hash_window(row + x));
                if (p->key != 0U && used < PROBE_TABLE / 2U) {
                    const uint64_t key = (uint64_t)(p->x + f->width - x) << 32U | (p->y + f->height - y);
                    probe *d = find_probe(f->directions, key);
                    used += (d->key == 0U) ? 1U : 0U;
                    *d = (probe){
                        .key = key, .x = p->x + f->width - x, .y = p->y + f->height - y, .count = d->count + 1U};
                    best = (d->count > best.count) ? *d : best;
                }
            }
        }
    }
    shifts[count] = (tit_shift){(int32_t)(best.x - f->width), (int32_t)(best.y - f->height)};
    return best.count >= LEAST_FOUND && shifts[count].x != 0;
}

/* How many pixels are alike at the start of two rows, or at their end when they are looked at from there. */
static uint32_t alike_from_left(const uint32_t *a, const uint32_t *b, uint32_t most) {
    uint32_t n = 0;
    while (n < most && a[n] == b[n]) {
        n += 1U;
    }
    return n;
}

static uint32_t alike_from_right(const uint32_t *a, const uint32_t *b, uint32_t most) {
    uint32_t n = 0;
    while (n < most && a[-(ptrdiff_t)n - 1] == b[-(ptrdiff_t)n - 1]) {
        n += 1U;
    }
    return n;
}

/* Turns strips into pixels, lets the rectangle grow to both sides within the next strip, and compares its pixels. */
static bool settle(const tit_move_finder *f, const growing *g, tit_move *out) {
    const uint32_t x = g->move.x * TIT_STRIP;
    const uint32_t end = (g->move.x + g->move.width == f->strips) ? f->width : (g->move.x + g->move.width) * TIT_STRIP;
    const uint32_t from_x = (uint32_t)((int64_t)x - g->shift.x);
    const uint32_t from_end = from_x + (end - x);
    uint32_t left = (x < from_x) ? x : from_x;
    uint32_t right = f->width - ((end > from_end) ? end : from_end);
    left = (left < TIT_STRIP) ? left : TIT_STRIP;
    right = (right < TIT_STRIP) ? right : TIT_STRIP;
    const bool is_shifted = g->shift.x != 0 || g->shift.y != 0; /* others were compared when they were hashed */
    for (uint32_t y = g->move.y; y < g->move.y + g->move.height; ++y) {
        const uint32_t *n = f->now_pixels + (size_t)y * f->width;
        const uint32_t *b = f->before_pixels + (size_t)((int64_t)y - g->shift.y) * f->width;
        if (is_shifted && memcmp(n + x, b + from_x, (end - x) * sizeof *n) != 0) {
            return false;
        }
        left = alike_from_right(n + x, b + from_x, left);
        right = alike_from_left(n + end, b + from_end, right);
    }
    *out = (tit_move){
        .x = x - left,
        .y = g->move.y,
        .width = end - x + left + right,
        .height = g->move.height,
        .from_x = from_x - left,
        .from_y = (uint32_t)((int64_t)g->move.y - g->shift.y),
    };
    return true;
}

typedef struct grower {
    tit_move_finder *finder;
    tit_moves *moves;
    uint32_t active;
} grower;

/* Adds strips of some rows to a stretch that is near, or as a new one. */
static void add_gap(tit_move_finder *f, tit_move strips) {
    tit_gaps *g = &f->gaps;
    const uint32_t left = strips.x * TIT_STRIP;
    const uint32_t end = strips.x + strips.width;
    const uint32_t right = (end == f->strips) ? f->width : end * TIT_STRIP;
    const uint32_t bottom = strips.y + strips.height;
    g->area += (uint64_t)(right - left) * strips.height;
    uint32_t i = 0;
    while (i < g->count &&
           (strips.y > g->items[i].top + g->items[i].height + NEAR_ROWS || g->items[i].top > bottom + NEAR_ROWS)) {
        i += 1U;
    }
    if (i == g->count && g->count < TIT_MOST_GAPS) {
        g->items[g->count++] =
            (titellus_rectangle){.left = left, .top = strips.y, .width = right - left, .height = strips.height};
        return;
    }
    titellus_rectangle *r = &g->items[(i < g->count) ? i : g->count - 1U];
    const uint32_t r_right = (r->left + r->width > right) ? r->left + r->width : right;
    const uint32_t r_bottom = (r->top + r->height > bottom) ? r->top + r->height : bottom;
    r->left = (left < r->left) ? left : r->left;
    r->top = (strips.y < r->top) ? strips.y : r->top;
    r->width = r_right - r->left;
    r->height = r_bottom - r->top;
}

static bool close_move(grower *w, const growing *g) {
    tit_move move;
    if ((uint64_t)g->move.width * g->move.height * TIT_STRIP < LEAST_AREA || w->moves->count == MOST_MOVES ||
        !settle(w->finder, g, &move)) {
        add_gap(w->finder, g->move);
        return true;
    }
    tit_move *items = tit_grow(w->moves->items, &w->moves->capacity, w->moves->count + 1U, sizeof *items);
    if (items == NULL) {
        return false;
    }
    w->moves->items = items;
    items[w->moves->count++] = move;
    w->moves->shifted += (g->shift.x != 0 || g->shift.y != 0) ? (uint64_t)move.width * move.height : 0U;
    return true;
}

static uint32_t run_of_moved(const tit_move_finder *f, uint32_t y, uint32_t s, tit_shift shift) {
    uint32_t end = s;
    while (end < f->strips && f->covered[end] == 0U && is_moved(f, y, end, shift)) {
        end += 1U;
    }
    return end - s;
}

/* Lets rectangles go on through a row where all of it has moved as they have, and starts new ones elsewhere. */
static bool grow_row(grower *w, uint32_t y, const tit_shift *shifts, uint32_t count) {
    tit_move_finder *f = w->finder;
    uint32_t kept = 0;
    memset(f->covered, 0, f->strips);
    for (uint32_t i = 0; i < w->active; ++i) {
        growing g = f->active[i];
        if (run_of_moved(f, y, g.move.x, g.shift) >= g.move.width) {
            memset(f->covered + g.move.x, 1, g.move.width);
            g.move.height += 1U;
            f->active[kept++] = g;
        } else if (!close_move(w, &g)) {
            return false;
        }
    }
    w->active = kept;
    for (uint32_t s = 0; s < f->strips;) {
        growing best = {.move = {.x = s, .y = y, .height = 1U}};
        for (uint32_t i = 0; i < count && f->covered[s] == 0U; ++i) {
            const uint32_t run = run_of_moved(f, y, s, shifts[i]);
            if (run > best.move.width) {
                best.move.width = run;
                best.shift = shifts[i];
            }
        }
        if (best.move.width > 0U) {
            f->active[w->active++] = best;
            memset(f->covered + s, 1, best.move.width);
            s += best.move.width;
        } else {
            if (f->covered[s] == 0U) {
                add_gap(f, (tit_move){.x = s, .y = y, .width = 1U, .height = 1U});
            }
            s += 1U;
        }
    }
    return true;
}

bool tit_find_moves(tit_move_finder *f, const tit_screen *now, const tit_screen *before, tit_moves *moves) {
    moves->count = 0;
    moves->shifted = 0;
    f->gaps = (tit_gaps){.count = 0};
    f->now_pixels = now->pixels;
    f->before_pixels = before->pixels;
    tit_shift shifts[2 + MOST_SHIFTS] = {{0}};
    uint32_t count = 1;
    const uint64_t changed = hash_pictures(f, now, before);
    if (changed >= LEAST_VOTES) {
        fill_table(f);
        while (count <= MOST_SHIFTS && find_shift(f, shifts, count)) {
            count += 1U;
        }
        count += find_direction(f, shifts, count, changed / OPEN_SHARE) ? 1U : 0U;
    }
    grower w = {.finder = f, .moves = moves};
    for (uint32_t y = 0; y < f->height; ++y) {
        if (!grow_row(&w, y, shifts, count)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < w.active; ++i) {
        if (!close_move(&w, &f->active[i])) {
            return false;
        }
    }
    return true;
}

const tit_gaps *tit_move_gaps(const tit_move_finder *f) {
    return &f->gaps;
}

/* Gives the pixels of a move, as far as they lie in a box, one colour. */
static void fill_move(uint32_t *pixels, uint32_t width, titellus_rectangle box, tit_move m, uint32_t colour) {
    const uint32_t left = (m.x > box.left) ? m.x : box.left;
    const uint32_t top = (m.y > box.top) ? m.y : box.top;
    const uint32_t right = (m.x + m.width < box.left + box.width) ? m.x + m.width : box.left + box.width;
    const uint32_t bottom = (m.y + m.height < box.top + box.height) ? m.y + m.height : box.top + box.height;
    for (uint32_t y = top; y < bottom; ++y) {
        uint32_t *row = pixels + (size_t)y * width;
        for (uint32_t x = left; x < right; ++x) {
            row[x] = colour;
        }
    }
}

static void fill(uint32_t *pixels, uint32_t width, titellus_rectangle box, const tit_moves *moves, uint32_t colour) {
    for (uint32_t i = 0; i < moves->count; ++i) {
        fill_move(pixels, width, box, moves->items[i], colour);
    }
}

static void fill_box(uint32_t *pixels, uint32_t width, titellus_rectangle box, uint32_t colour) {
    fill_move(pixels, width, box, (tit_move){.x = box.left, .y = box.top, .width = box.width, .height = box.height},
              colour);
}

void tit_mask_moves(const uint32_t *now, uint32_t width, uint32_t height, const tit_gaps *gaps, const tit_moves *moves,
                    tit_masked *masked) {
    uint32_t *to = masked->pixels;
    uint32_t common = masked->colour; /* leads a count of all that are left, if one colour has the majority */
    uint32_t lead = 0;
    for (uint32_t i = 0; masked->is_flat && i < masked->gaps.count; ++i) {
        fill_box(to, width, masked->gaps.items[i], masked->colour);
    }
    for (uint32_t i = 0; i < gaps->count; ++i) {
        const titellus_rectangle r = gaps->items[i];
        for (uint32_t y = r.top; y < r.top + r.height; ++y) {
            const size_t at = (size_t)y * width + r.left;
            memcpy(to + at, now + at, r.width * sizeof *now);
        }
        fill(to, width, r, moves, 0U); /* no pixel is 0, since the fourth byte is 255 */
        for (uint32_t y = r.top; y < r.top + r.height; ++y) {
            const uint32_t *row = to + (size_t)y * width + r.left;
            for (uint32_t x = y % SAMPLE_STEP; x < r.width; x += SAMPLE_STEP) {
                if (row[x] != 0U) {
                    common = (lead == 0U) ? row[x] : common;
                    lead = (row[x] == common) ? lead + 1U : lead - 1U;
                }
            }
        }
    }
    if (masked->is_flat && common == masked->colour) {
        for (uint32_t i = 0; i < gaps->count; ++i) {
            fill(to, width, gaps->items[i], moves, common);
        }
    } else {
        const titellus_rectangle all = {.width = width, .height = height};
        fill_box(to, width, all, common);
        for (uint32_t i = 0; i < gaps->count; ++i) {
            const titellus_rectangle r = gaps->items[i];
            for (uint32_t y = r.top; y < r.top + r.height; ++y) {
                const size_t at = (size_t)y * width + r.left;
                memcpy(to + at, now + at, r.width * sizeof *now);
            }
            fill(to, width, r, moves, common);
        }
    }
    masked->is_flat = true;
    masked->colour = common;
    masked->gaps = *gaps;
}
