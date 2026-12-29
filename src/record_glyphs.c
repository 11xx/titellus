#include "record_glyphs.h"

#include <string.h>

#include "memory.h"

enum {
    LEAST_RUN = 8, /* equal pixels in a row that are ground */
    MOST_WIDTH = 160,
    MOST_HEIGHT = 48,
    LEAST_AREA = 24, /* pixels; smaller ones are written again at less cost */
    MARGIN_X = 24, /* pixels around a part that are looked at too, so that shapes at its edges are seen whole */
    MARGIN_Y = 24,
    MOST_FOUND = 4000, /* in one frame */
    BOOK_SIZE = 1 << 15, /* places for shapes, a power of two */
    BOOK_FILL = BOOK_SIZE / 2,
};

/* Pixels of a row that stand out, and the shape that they belong to. */
typedef struct ink_run {
    uint32_t start;
    uint32_t end;
    uint32_t shape;
} ink_run;

typedef struct shape {
    uint32_t parent; /* another shape that this one is a part of, or itself */
    uint32_t left;
    uint32_t top;
    uint32_t right;
    uint32_t bottom;
} shape;

typedef struct known {
    uint64_t key; /* 0 for a free place */
    uint32_t x;
    uint32_t y;
    uint16_t width;
    uint16_t height;
    uint32_t letters; /* so many shapes behind this one in a list are parts of it */
} known;

struct tit_glyph_book {
    uint32_t width;
    uint32_t height;
    known *book;
    known *spare; /* for making it anew */
    uint32_t count;
    bool knows_saved;
    ink_run *above;
    ink_run *here;
    shape *shapes;
    size_t shape_capacity;
    uint32_t shape_count;
    known *fresh; /* the shapes on the last part that was asked about */
    size_t fresh_capacity;
    uint32_t fresh_count;
};

tit_glyph_book *tit_glyph_book_open(uint32_t width, uint32_t height) {
    tit_glyph_book *b = tit_new_zeroed(1U, sizeof *b);
    if (b == NULL) {
        return NULL;
    }
    b->width = width;
    b->height = height;
    b->book = tit_new_zeroed(BOOK_SIZE, sizeof *b->book);
    b->spare = tit_new_zeroed(BOOK_SIZE, sizeof *b->spare);
    b->above = tit_new(((size_t)width / 2U + 2U) * sizeof *b->above);
    b->here = tit_new(((size_t)width / 2U + 2U) * sizeof *b->here);
    if (b->book == NULL || b->spare == NULL || b->above == NULL || b->here == NULL) {
        tit_glyph_book_close(b);
        return NULL;
    }
    return b;
}

void tit_glyph_book_close(tit_glyph_book *b) {
    if (b != NULL) {
        tit_drop(b->book);
        tit_drop(b->spare);
        tit_drop(b->above);
        tit_drop(b->here);
        tit_drop(b->shapes);
        tit_drop(b->fresh);
        tit_drop(b);
    }
}

void tit_glyph_book_forget(tit_glyph_book *b) {
    b->knows_saved = false;
}

static uint32_t root_of(tit_glyph_book *b, uint32_t i) {
    while (b->shapes[i].parent != i) {
        b->shapes[i].parent = b->shapes[b->shapes[i].parent].parent;
        i = b->shapes[i].parent;
    }
    return i;
}

static uint32_t join(tit_glyph_book *b, uint32_t i, uint32_t k) {
    i = root_of(b, i);
    k = root_of(b, k);
    if (i == k) {
        return i;
    }
    shape *a = &b->shapes[(i < k) ? i : k];
    shape *c = &b->shapes[(i < k) ? k : i];
    a->left = (c->left < a->left) ? c->left : a->left;
    a->top = (c->top < a->top) ? c->top : a->top;
    a->right = (c->right > a->right) ? c->right : a->right;
    a->bottom = (c->bottom > a->bottom) ? c->bottom : a->bottom;
    c->parent = a->parent;
    return a->parent;
}

/* Lists the runs of pixels between grounds. x counts from the start of the part. */
static uint32_t find_runs(const uint32_t *row, uint32_t width, ink_run *runs) {
    uint32_t count = 0;
    uint32_t start = 0; /* of what is no ground */
    uint32_t x = 0;
    while (x < width) {
        uint32_t end = x + 1U;
        while (end < width && row[end] == row[x]) {
            end += 1U;
        }
        if (end - x >= LEAST_RUN) {
            if (x > start) {
                runs[count++] = (ink_run){.start = start, .end = x};
            }
            start = end;
        }
        x = end;
    }
    if (width > start) {
        runs[count++] = (ink_run){.start = start, .end = width};
    }
    return count;
}

/* Gives each run of a row the shape of those above that it touches, or a new one. */
static bool link_runs(tit_glyph_book *b, uint32_t y, uint32_t above_count, uint32_t count) {
    uint32_t a = 0;
    for (uint32_t i = 0; i < count; ++i) {
        ink_run *run = &b->here[i];
        shape *grown = tit_grow(b->shapes, &b->shape_capacity, (size_t)b->shape_count + 1U, sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        b->shapes = grown;
        run->shape = UINT32_MAX;
        while (a < above_count && b->above[a].end < run->start) {
            a += 1U;
        }
        for (uint32_t k = a; k < above_count && b->above[k].start <= run->end; ++k) {
            run->shape =
                (run->shape == UINT32_MAX) ? root_of(b, b->above[k].shape) : join(b, run->shape, b->above[k].shape);
        }
        if (run->shape == UINT32_MAX) {
            run->shape = b->shape_count++;
            b->shapes[run->shape] =
                (shape){.parent = run->shape, .left = run->start, .top = y, .right = run->end, .bottom = y + 1U};
        } else {
            shape *s = &b->shapes[run->shape];
            s->left = (run->start < s->left) ? run->start : s->left;
            s->right = (run->end > s->right) ? run->end : s->right;
            s->bottom = y + 1U;
        }
    }
    return true;
}

static uint64_t hash_box(const tit_glyph_book *b, const uint32_t *pixels, const known *box) {
    uint64_t h = (uint64_t)box->width << 16U | box->height;
    for (uint32_t y = 0; y < box->height; ++y) {
        const uint32_t *row = pixels + (size_t)(box->y + y) * b->width + box->x;
        for (uint32_t x = 0; x < box->width; ++x) {
            h = (h ^ row[x]) * UINT64_C(0xD6E8FEB86659FD93);
            h ^= h >> 32U;
        }
    }
    return h | 1U;
}

static bool add_fresh(tit_glyph_book *b, const uint32_t *pixels, known k) {
    known *fresh = tit_grow(b->fresh, &b->fresh_capacity, (size_t)b->fresh_count + 1U, sizeof *fresh);
    if (fresh == NULL) {
        return false;
    }
    b->fresh = fresh;
    k.key = hash_box(b, pixels, &k);
    fresh[b->fresh_count++] = k;
    return true;
}

/* Cuts off rows of the ground at the top and the bottom. */
static known tighten(const tit_glyph_book *b, const uint32_t *pixels, uint32_t ground, known k) {
    uint32_t top = k.height;
    uint32_t bottom = 0;
    for (uint32_t y = 0; y < k.height; ++y) {
        const uint32_t *row = pixels + (size_t)(k.y + y) * b->width + k.x;
        for (uint32_t x = 0; x < k.width; ++x) {
            if (row[x] != ground) {
                top = (y < top) ? y : top;
                bottom = y + 1U;
                break;
            }
        }
    }
    k.y += (bottom > 0U) ? top : 0U;
    k.height = (uint16_t)((bottom > 0U) ? bottom - top : 0U);
    return k;
}

/* Adds a word, and then the letters between its blank columns. */
static bool add_word(tit_glyph_book *b, const uint32_t *pixels, const known *word) {
    bool has_ink[MOST_WIDTH + 1] = {false};
    const uint32_t *corner = pixels + (size_t)word->y * b->width + word->x;
    const uint32_t ground = (word->x > 0U) ? corner[-1] : corner[word->width];
    for (uint32_t y = 0; y < word->height; ++y) {
        for (uint32_t x = 0; x < word->width; ++x) {
            has_ink[x] = has_ink[x] || corner[(size_t)y * b->width + x] != ground;
        }
    }
    const uint32_t index = b->fresh_count;
    if (!add_fresh(b, pixels, *word)) {
        return false;
    }
    for (uint32_t x = 0; x < word->width;) {
        uint32_t end = x;
        while (has_ink[end]) {
            end += 1U;
        }
        known letter = *word;
        letter.x += x;
        letter.width = (uint16_t)(end - x);
        letter = (end > x) ? tighten(b, pixels, ground, letter) : letter;
        if ((uint32_t)letter.width * letter.height >= LEAST_AREA && letter.width < word->width) {
            if (!add_fresh(b, pixels, letter)) {
                return false;
            }
            b->fresh[index].letters += 1U;
        }
        x = end + 1U;
    }
    return true;
}

/* Lists the shapes on a part of a picture that are neither too large nor too small. */
static bool list_shapes(tit_glyph_book *b, const uint32_t *pixels, titellus_rectangle part) {
    uint32_t above_count = 0;
    b->shape_count = 0;
    for (uint32_t y = 0; y < part.height; ++y) {
        const uint32_t count = find_runs(pixels + (size_t)(part.top + y) * b->width + part.left, part.width, b->here);
        if (!link_runs(b, y, above_count, count)) {
            return false;
        }
        ink_run *former = b->above;
        b->above = b->here;
        b->here = former;
        above_count = count;
    }
    for (uint32_t i = 0; i < b->shape_count; ++i) {
        const shape *s = &b->shapes[i];
        const uint32_t width = s->right - s->left;
        const uint32_t height = s->bottom - s->top;
        if (s->parent != i || width > MOST_WIDTH || height > MOST_HEIGHT || width * height < LEAST_AREA ||
            width == b->width) {
            continue;
        }
        const known word = {
            .x = part.left + s->left, .y = part.top + s->top, .width = (uint16_t)width, .height = (uint16_t)height};
        if (!add_word(b, pixels, &word)) {
            return false;
        }
    }
    return true;
}

static known *find_known(known *book, uint64_t key) {
    uint32_t at = (uint32_t)(key >> 24U) & (BOOK_SIZE - 1U);
    while (book[at].key != 0U && book[at].key != key) {
        at = (at + 1U) & (BOOK_SIZE - 1U);
    }
    return &book[at];
}

/* A full book takes no more shapes, only better places of those that it has. */
static void add_known(tit_glyph_book *b, const known *k) {
    known *to = find_known(b->book, k->key);
    if (to->key != 0U || b->count < BOOK_FILL) {
        b->count += (to->key == 0U) ? 1U : 0U;
        *to = *k;
    }
}

static bool is_same(const tit_glyph_book *b, const uint32_t *now, const known *to, const uint32_t *saved,
                    const known *from) {
    if (to->width != from->width || to->height != from->height) {
        return false;
    }
    for (uint32_t y = 0; y < to->height; ++y) {
        if (memcmp(now + (size_t)(to->y + y) * b->width + to->x, saved + (size_t)(from->y + y) * b->width + from->x,
                   to->width * sizeof *now) != 0) {
            return false;
        }
    }
    return true;
}

static bool is_covered(const tit_moves *moves, uint32_t count, const known *k) {
    for (uint32_t i = 0; i < count; ++i) {
        const tit_move *m = &moves->items[i];
        if (m->x <= k->x && m->y <= k->y && m->x + m->width >= k->x + k->width &&
            m->y + m->height >= k->y + k->height) {
            return true;
        }
    }
    return false;
}

/* Appends what lies inside of the bounds. */
static void add_move(tit_moves *moves, const known *to, const known *from, titellus_rectangle bounds) {
    const uint32_t left = (to->x > bounds.left) ? to->x : bounds.left;
    const uint32_t top = (to->y > bounds.top) ? to->y : bounds.top;
    uint32_t right = to->x + to->width;
    uint32_t bottom = to->y + to->height;
    right = (right < bounds.left + bounds.width) ? right : bounds.left + bounds.width;
    bottom = (bottom < bounds.top + bounds.height) ? bottom : bounds.top + bounds.height;
    if (left < right && top < bottom) {
        moves->items[moves->count++] = (tit_move){
            .x = left,
            .y = top,
            .width = right - left,
            .height = bottom - top,
            .from_x = from->x + (left - to->x),
            .from_y = from->y + (top - to->y),
        };
    }
}

/* Learns the shapes on the saved picture. */
static bool learn_saved(tit_glyph_book *b, const uint32_t *saved) {
    memset(b->book, 0, BOOK_SIZE * sizeof *b->book);
    b->count = 0;
    b->fresh_count = 0;
    if (!list_shapes(b, saved, (titellus_rectangle){.width = b->width, .height = b->height})) {
        return false;
    }
    for (uint32_t i = 0; i < b->fresh_count; ++i) {
        add_known(b, &b->fresh[i]);
    }
    b->knows_saved = true;
    return true;
}

static titellus_rectangle with_margin(const tit_glyph_book *b, titellus_rectangle r) {
    const uint32_t left = (r.left < MARGIN_X) ? r.left : MARGIN_X;
    const uint32_t top = (r.top < MARGIN_Y) ? r.top : MARGIN_Y;
    const uint32_t right = b->width - r.left - r.width;
    const uint32_t bottom = b->height - r.top - r.height;
    return (titellus_rectangle){
        .left = r.left - left,
        .top = r.top - top,
        .width = left + r.width + ((right < MARGIN_X) ? right : MARGIN_X),
        .height = top + r.height + ((bottom < MARGIN_Y) ? bottom : MARGIN_Y),
    };
}

bool tit_find_glyphs(tit_glyph_book *b, const uint32_t *now, const uint32_t *saved, const titellus_rectangle *parts,
                     uint32_t count, titellus_rectangle bounds, tit_moves *moves) {
    if (!b->knows_saved && !learn_saved(b, saved)) {
        return false;
    }
    b->fresh_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!list_shapes(b, now, with_margin(b, parts[i]))) {
            return false;
        }
    }
    const uint32_t before = moves->count;
    tit_move *items = tit_grow(moves->items, &moves->capacity, (size_t)before + b->fresh_count + 1U, sizeof *items);
    if (items == NULL) {
        return false;
    }
    moves->items = items;
    for (uint32_t i = 0; i < b->fresh_count && moves->count < before + MOST_FOUND; ++i) {
        const known *k = &b->fresh[i];
        const known *from = find_known(b->book, k->key);
        if (is_covered(moves, before, k)) {
            i += k->letters;
        } else if (from->key != 0U && is_same(b, now, k, saved, from)) {
            add_move(moves, k, from, bounds);
            i += k->letters;
        }
    }
    return true;
}

void tit_glyph_book_advance(tit_glyph_book *b, const tit_moves *moves, uint32_t count) {
    known *former = b->book;
    b->book = b->spare;
    b->spare = former;
    b->count = 0;
    memset(b->book, 0, BOOK_SIZE * sizeof *b->book);
    for (uint32_t i = 0; i < BOOK_SIZE; ++i) {
        known k = former[i];
        bool has_moved = false;
        for (uint32_t m = 0; k.key != 0U && m < count && !has_moved; ++m) {
            const tit_move *move = &moves->items[m];
            if (k.x >= move->from_x && k.y >= move->from_y && k.x + k.width <= move->from_x + move->width &&
                k.y + k.height <= move->from_y + move->height) {
                k.x = k.x - move->from_x + move->x;
                k.y = k.y - move->from_y + move->y;
                has_moved = true;
            }
        }
        if (has_moved) {
            add_known(b, &k);
        }
    }
    for (uint32_t i = 0; i < b->fresh_count; ++i) {
        add_known(b, &b->fresh[i]);
    }
}
