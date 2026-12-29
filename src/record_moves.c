#include "record_moves.h"

#include <string.h>

#include "memory.h"

enum {
    MOST_SHIFTS = 3,
    LEAST_VOTES = 24, /* parts of rows that have to have moved alike */
    LEAST_AREA = 1024, /* pixels of a rectangle that is worth its place in the list */
    MOST_MOVES = 256,
    SAMPLES = 512,
    PIXEL_BYTES = 4,
    TABLE_FILL = 2, /* places for each entry, at least */
};

#define AMBIGUOUS UINT32_MAX /* the row of what comes in more than one */

/* A rectangle that may still grow downwards. */
typedef struct growing {
    tit_move move; /* in strips from left to right, and in rows */
    int32_t shift; /* rows that it has moved down by */
} growing;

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
    uint32_t *votes; /* for each shift */
    uint64_t uncovered;
};

static uint32_t strip_width(const tit_move_finder *f, uint32_t strip) {
    const uint32_t left = f->width - strip * TIT_STRIP;
    return (left < TIT_STRIP) ? left : TIT_STRIP;
}

static uint64_t hash_pixels(const uint32_t *pixels, uint32_t count) {
    uint64_t a = UINT64_C(0x9E3779B97F4A7C15);
    uint64_t b = UINT64_C(0xC2B2AE3D27D4EB4F);
    uint32_t i = 0;
    for (; i + 4U <= count; i += 4U) {
        uint64_t pair[2];
        memcpy(pair, pixels + i, sizeof pair);
        a = (a ^ pair[0]) * UINT64_C(0xD6E8FEB86659FD93);
        b = (b ^ pair[1]) * UINT64_C(0xA0761D6478BD642F);
        a ^= a >> 32U;
        b ^= b >> 29U;
    }
    for (; i < count; ++i) {
        a = (a ^ pixels[i]) * UINT64_C(0xD6E8FEB86659FD93);
        a ^= a >> 32U;
    }
    a = (a ^ (b << 23U | b >> 41U)) * UINT64_C(0x9E3779B97F4A7C15);
    return a ^ a >> 32U;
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
    if (f->now == NULL || f->before == NULL || f->covered == NULL || f->active == NULL || f->table == NULL ||
        f->votes == NULL) {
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
static uint64_t hash_pictures(tit_move_finder *f, const uint32_t *now, const uint32_t *before) {
    uint64_t changed = 0;
    for (uint32_t y = 0; y < f->height; ++y) {
        uint64_t *now_row = f->now + (size_t)y * f->strips;
        uint64_t *before_row = f->before + (size_t)y * f->strips;
        const uint32_t *now_pixels = now + (size_t)y * f->width;
        const uint32_t *before_pixels = before + (size_t)y * f->width;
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

static bool is_moved(const tit_move_finder *f, uint32_t y, uint32_t s, int32_t shift) {
    const int64_t from = (int64_t)y - shift;
    return from >= 0 && from < f->height &&
           f->now[(size_t)y * f->strips + s] == f->before[(size_t)from * f->strips + s];
}

/* The shift that explains the most of what has changed and is not explained by those found before. */
static bool find_shift(tit_move_finder *f, int32_t *shifts, uint32_t count) {
    memset(f->votes, 0, 2U * (size_t)f->height * sizeof *f->votes);
    for (uint32_t y = 0; y < f->height; ++y) {
        for (uint32_t s = 0; s < f->strips; ++s) {
            bool is_open = tells_place(f, f->now, y, s);
            for (uint32_t i = 0; i < count && is_open; ++i) {
                is_open = !is_moved(f, y, s, shifts[i]);
            }
            if (is_open) {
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
    shifts[count] = (int32_t)best - (int32_t)f->height;
    return best != f->height && f->votes[best] >= LEAST_VOTES;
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
static bool settle(const tit_move_finder *f, const uint32_t *now, const uint32_t *before, const growing *g,
                   tit_move *out) {
    const uint32_t x = g->move.x * TIT_STRIP;
    const uint32_t end = (g->move.x + g->move.width == f->strips) ? f->width : (g->move.x + g->move.width) * TIT_STRIP;
    uint32_t left = (x < TIT_STRIP) ? x : TIT_STRIP;
    uint32_t right = (f->width - end < TIT_STRIP) ? f->width - end : TIT_STRIP;
    for (uint32_t y = g->move.y; y < g->move.y + g->move.height; ++y) {
        const uint32_t *n = now + (size_t)y * f->width;
        const uint32_t *b = before + (size_t)((int64_t)y - g->shift) * f->width;
        if (memcmp(n + x, b + x, (end - x) * sizeof *n) != 0) {
            return false;
        }
        left = alike_from_right(n + x, b + x, left);
        right = alike_from_left(n + end, b + end, right);
    }
    *out = (tit_move){
        .x = x - left,
        .y = g->move.y,
        .width = end - x + left + right,
        .height = g->move.height,
        .from_x = x - left,
        .from_y = (uint32_t)((int64_t)g->move.y - g->shift),
    };
    return true;
}

typedef struct grower {
    tit_move_finder *finder;
    const uint32_t *now;
    const uint32_t *before;
    tit_moves *moves;
    uint32_t active;
} grower;

static bool close_move(grower *w, const growing *g) {
    tit_move move;
    if ((uint64_t)g->move.width * g->move.height * TIT_STRIP < LEAST_AREA || w->moves->count == MOST_MOVES ||
        !settle(w->finder, w->now, w->before, g, &move)) {
        return true;
    }
    tit_move *items = tit_grow(w->moves->items, &w->moves->capacity, w->moves->count + 1U, sizeof *items);
    if (items == NULL) {
        return false;
    }
    w->moves->items = items;
    items[w->moves->count++] = move;
    w->moves->shifted += (g->shift != 0) ? (uint64_t)move.width * move.height : 0U;
    return true;
}

static uint32_t run_of_moved(const tit_move_finder *f, uint32_t y, uint32_t s, int32_t shift) {
    uint32_t end = s;
    while (end < f->strips && f->covered[end] == 0U && is_moved(f, y, end, shift)) {
        end += 1U;
    }
    return end - s;
}

/* Lets rectangles go on through a row where all of it has moved as they have, and starts new ones elsewhere. */
static bool grow_row(grower *w, uint32_t y, const int32_t *shifts, uint32_t count) {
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
            f->uncovered += (f->covered[s] == 0U) ? strip_width(f, s) : 0U;
            s += 1U;
        }
    }
    return true;
}

bool tit_find_moves(tit_move_finder *f, const uint32_t *now, const uint32_t *before, tit_moves *moves) {
    moves->count = 0;
    moves->shifted = 0;
    f->uncovered = 0;
    int32_t shifts[1 + MOST_SHIFTS] = {0};
    uint32_t count = 1;
    if (hash_pictures(f, now, before) >= LEAST_VOTES) {
        fill_table(f);
        while (count <= MOST_SHIFTS && find_shift(f, shifts, count)) {
            count += 1U;
        }
    }
    grower w = {.finder = f, .now = now, .before = before, .moves = moves};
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

uint64_t tit_uncovered(const tit_move_finder *f) {
    return f->uncovered;
}

/* The next pixel of a row, from x on, that no move covers, and how many follow it. */
static uint32_t skip_covered(const tit_moves *moves, uint32_t y, uint32_t x, uint32_t width, uint32_t *end) {
    bool moved = true;
    while (moved) {
        moved = false;
        *end = width;
        for (uint32_t i = 0; i < moves->count; ++i) {
            const tit_move *m = &moves->items[i];
            if (y < m->y || y >= m->y + m->height) {
                continue;
            }
            if (x >= m->x && x < m->x + m->width) {
                x = m->x + m->width;
                moved = true;
            } else if (m->x > x && m->x < *end) {
                *end = m->x;
            }
        }
    }
    return x;
}

void tit_mask_moves(const uint32_t *now, uint32_t width, uint32_t height, const tit_moves *moves, uint32_t *masked) {
    uint32_t common = 0xFF000000U; /* the colour that leads a count of all, if one has the majority */
    uint32_t lead = 0;
    const uint32_t step = (width < SAMPLES) ? 1U : width / SAMPLES;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t end = 0;
        for (uint32_t x = skip_covered(moves, y, 0U, width, &end); x < width;
             x = skip_covered(moves, y, end, width, &end)) {
            for (uint32_t i = x; i < end; i += step) {
                const uint32_t pixel = now[(size_t)y * width + i];
                common = (lead == 0U) ? pixel : common;
                lead = (pixel == common) ? lead + 1U : lead - 1U;
            }
        }
    }
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *to = masked + (size_t)y * width;
        const uint32_t *from = now + (size_t)y * width;
        uint32_t done = 0;
        while (done < width) {
            uint32_t end = 0;
            const uint32_t x = skip_covered(moves, y, done, width, &end);
            for (uint32_t i = done; i < x; ++i) {
                to[i] = common;
            }
            if (x < width) {
                memcpy(to + x, from + x, (end - x) * sizeof *to);
            }
            done = (x < width) ? end : width;
        }
    }
}
