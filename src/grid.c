#include "grid.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"
#include "slots.h"

#if TIT_VECTORS
#include "vectors.h"
#endif

enum {
    TRIED_LINES = 16,
    LEAST_CELLS = 64, /* that are not blank, in half of those lines */
    MOST_NEW = 4, /* one cell in so many may be new there */
    MOST_INK = 2, /* one pixel in so many of the cells of a line that are not blank may be ink */
    MOST_FULL = 5, /* cells in lines that are mostly ink, for so many that are not blank */
    MOST_LEFT_OUT = 3, /* cells, for so many in lines that are taken */
    MOST_ALONE = 2, /* and one in so many of their ink in cells that come nowhere else; a run of one cell counts once */
    LINES_AT_ONCE = 4,
    CROSSED_LINES = 8,
    CROSSED_ROWS = 4, /* of each, where letters have most of their ink */
    MOST_CROSSED = 2, /* as many times more often ink goes on within cells than between them */
    BASE_VOTES = 16, /* corners of cells that are asked for the colour of a line */
    LEAST_SLOTS = 1 << 10,
    MOST_CELLS = 1 << 23, /* which all tables have room for */
};

/* Stands for a hash, not a number yet. */
static const uint64_t is_hash = UINT64_C(1) << 63U;
/* Hashes only hint at what is alike. A test build keeps next to nothing of them, so that they are often wrong. */
#ifdef TIT_WEAK_HASHES
static const uint64_t kept_bits = 3;
#else
static const uint64_t kept_bits = UINT64_MAX;
#endif

typedef struct grid_work {
    tit_grid *g;
    const tit_maps *maps;
    uint8_t *is_read; /* for each line */
} grid_work;

/* The colour that most corners of the cells of a line have, if there is one, or that of some. */
static uint32_t common_base(const tit_grid *g, const tit_pane *pane, uint32_t y) {
    uint32_t base = 0;
    uint32_t lead = 0;
    for (uint32_t i = 0; i < BASE_VOTES; ++i) {
        const uint32_t column = (uint32_t)((uint64_t)i * pane->columns / BASE_VOTES);
        const uint32_t vote = tit_view_pixel(g->view, pane->x + column * g->rhythm.cell_width, y);
        base = (lead == 0U) ? vote : base;
        lead = (vote == base) ? lead + 1U : lead - 1U;
    }
    return base;
}

static uint32_t line_of(uint32_t i, uint32_t count, uint32_t lines) {
    return (uint32_t)((2U * (uint64_t)i + 1U) * lines / (2U * count));
}

/* Whether a pixel and the one to its left are both ink, that is, unlike those above the letters. */
static bool is_crossed(const tit_grid *g, uint32_t x, uint32_t y, uint32_t top) {
    return tit_view_pixel(g->view, x, y) != tit_view_pixel(g->view, x, top) &&
           tit_view_pixel(g->view, x - 1U, y) != tit_view_pixel(g->view, x - 1U, top);
}

/* Letters that go on, in some rows of some lines: from one cell into the next, and in the middle of a cell. */
typedef struct crossings {
    uint32_t before; /* where cells begin with their blankest column */
    uint32_t behind; /* where they begin with the next one */
    uint32_t middles;
} crossings;

/* A line that is nearly all ink in the middle is a picture or a bar and says nothing. */
static crossings count_crossings(const tit_grid *g, const tit_pane *pane, uint32_t rows) {
    const tit_rhythm *r = &g->rhythm;
    const uint32_t seen = (r->lines < CROSSED_LINES) ? r->lines : CROSSED_LINES;
    crossings all = {0};
    for (uint32_t i = 0; i < seen; ++i) {
        const uint32_t top = r->y + line_of(i, seen, r->lines) * r->cell_height;
        crossings own = {0};
        for (uint32_t row = 0; row < rows; ++row) {
            const uint32_t y = top + (2U * row + 3U) * r->cell_height / (2U * rows + 4U);
            for (uint32_t c = 1; c < pane->columns; ++c) {
                const uint32_t x = pane->x + pane->blankest + c * r->cell_width;
                own.before += is_crossed(g, x, y, top) ? 1U : 0U;
                own.behind += is_crossed(g, x + 1U, y, top) ? 1U : 0U;
                own.middles += is_crossed(g, x + r->cell_width / 2U, y, top) ? 1U : 0U;
            }
        }
        if (own.middles * 4U <= (pane->columns - 1U) * rows * 3U) {
            all.before += own.before;
            all.behind += own.behind;
            all.middles += own.middles;
        }
    }
    return all;
}

/* How unlike the ink in the cells of two panes is, when those of the second begin with this column. */
static uint64_t compare_panes(const tit_pane *a, uint32_t a_first, const tit_pane *b, uint32_t b_first,
                              uint32_t width) {
    uint64_t a_sum = 0;
    uint64_t b_sum = 0;
    for (uint32_t k = 0; k < width; ++k) {
        a_sum += a->ink[k];
        b_sum += b->ink[k];
    }
    uint64_t unlike = 0;
    for (uint32_t k = 0; k < width; ++k) {
        const uint64_t a_share = a->ink[(a_first + k) % width] * b_sum;
        const uint64_t b_share = b->ink[(b_first + k) % width] * a_sum;
        unlike += (a_share > b_share) ? a_share - b_share : b_share - a_share;
    }
    return unlike;
}

/*
 * Finds on which side of their blankest column cells begin. False if letters do not end where cells do. Where both
 * sides are as good, letters should stand in their cells as they do in another pane, so that they are the same ones.
 */
static bool settle_panes(tit_grid *g) {
    tit_pane *panes = g->rhythm.panes;
    const uint32_t width = g->rhythm.cell_width;
    crossings found[TIT_MOST_PANES];
    uint32_t sure = 0; /* a pane that shows its side, if there is one */
    for (uint32_t i = g->rhythm.pane_count; i-- > 0U;) {
        found[i] = count_crossings(g, &panes[i], CROSSED_ROWS);
        if (found[i].behind == found[i].before) { /* the few pixels that are there may be in other rows */
            found[i] = count_crossings(g, &panes[i], g->rhythm.cell_height - 2U);
        }
        sure = (found[i].behind != found[i].before) ? i : sure;
    }
    const uint32_t first = panes[sure].blankest + ((found[sure].behind <= found[sure].before) ? 1U : 0U);
    uint32_t borders = 0;
    uint32_t middles = 0;
    for (uint32_t i = 0; i < g->rhythm.pane_count; ++i) {
        tit_pane *pane = &panes[i];
        const uint32_t before = pane->blankest;
        bool is_behind = found[i].behind < found[i].before;
        if (found[i].behind == found[i].before) {
            is_behind = compare_panes(&panes[sure], first, pane, before + 1U, width) <=
                        compare_panes(&panes[sure], first, pane, before, width);
        }
        borders += is_behind ? found[i].behind : found[i].before;
        middles += found[i].middles;
        pane->x += (is_behind ? before + 1U : before) % width;
        pane->columns = (pane->end - pane->x) / width;
        g->columns += pane->columns;
    }
    return borders * MOST_CROSSED <= middles;
}

/* How many cells lie in lines that are mostly ink in the middle: bars and pictures. */
static uint32_t count_full_cells(const tit_grid *g) {
    const tit_rhythm *r = &g->rhythm;
    uint32_t cells = 0;
    for (uint32_t i = 0; i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t top = r->y + i / r->pane_count * r->cell_height;
        const uint32_t base = common_base(g, pane, top);
        uint32_t ink = 0;
        for (uint32_t k = 0; k < BASE_VOTES; ++k) {
            const uint32_t x = pane->x + (uint32_t)((uint64_t)k * pane->columns / BASE_VOTES) * r->cell_width;
            ink += (tit_view_pixel(g->view, x, top + r->cell_height / 2U) != base) ? 1U : 0U;
        }
        cells += (ink * 4U >= BASE_VOTES * 3U) ? pane->columns : 0U;
    }
    return cells;
}

static uint64_t load_bytes(const uint8_t *p) {
    uint64_t bytes;
    memcpy(&bytes, p, sizeof bytes);
    return bytes;
}

/* The bits of eight bytes that begin with a pixel which have no meaning. */
static uint64_t ignored_bits(const tit_view *v) {
    return (v->bytes == 4U) ? (uint64_t)v->ignored << 32U | v->ignored : 0U;
}

static const uint8_t *cell_at(const tit_grid *g, uint32_t x, uint32_t y) {
    return g->view->pixels + y * g->view->stride + (size_t)x * g->view->bytes;
}

/* Covers every pixel of a cell. */
static uint64_t hash_cell(const tit_grid *g, const uint8_t *p, uint32_t base) {
    const uint64_t kept = ~ignored_bits(g->view);
    const size_t last = (size_t)g->rhythm.cell_width * g->view->bytes - sizeof(uint64_t);
    uint64_t hash = base;
    for (uint32_t row = 0; row < g->rhythm.cell_height; ++row, p += g->view->stride) {
        uint64_t sum = load_bytes(p + last) & kept;
        for (size_t at = 0; at < last; at += sizeof(uint64_t)) {
            sum = (sum << 23U | sum >> 41U) + (load_bytes(p + at) & kept);
        }
        hash = (hash ^ hash >> 32U ^ sum) * UINT64_C(0x9E3779B97F4A7C15);
    }
    return ((hash ^ hash >> 32U) & kept_bits) | is_hash;
}

static bool is_same_cell(const tit_grid *g, const uint8_t *a, const uint8_t *b) {
    const size_t last = (size_t)g->rhythm.cell_width * g->view->bytes - sizeof(uint64_t);
    uint64_t unlike = 0;
    for (uint32_t row = 0; row < g->rhythm.cell_height; ++row, a += g->view->stride, b += g->view->stride) {
        unlike |= load_bytes(a + last) ^ load_bytes(b + last);
        for (size_t at = 0; at < last; at += sizeof(uint64_t)) {
            unlike |= load_bytes(a + at) ^ load_bytes(b + at);
        }
    }
    return (unlike & ~ignored_bits(g->view)) == 0U;
}

#if TIT_VECTORS
enum { HALF = 16 }; /* bytes; a row of a cell is read from both ends in pieces of this size, which may overlap */

TIT_AVX2 static __m256i load_ends(const uint8_t *p, size_t at, size_t last) {
    const __m128i low = _mm_loadu_si128((const __m128i *)(const void *)(p + at));
    return _mm256_inserti128_si256(_mm256_castsi128_si256(low),
                                   _mm_loadu_si128((const __m128i *)(const void *)(p + last - at)), 1);
}

TIT_AVX2 static uint64_t hash_cell_avx2(const tit_grid *g, const uint8_t *p, uint32_t base) {
    const __m256i kept = _mm256_set1_epi64x((long long)~ignored_bits(g->view));
    const __m256i factor = _mm256_set1_epi32((int)0x9E3779B1U);
    const size_t last = (size_t)g->rhythm.cell_width * g->view->bytes - HALF;
    __m256i sums = _mm256_set1_epi32((int)base);
    for (uint32_t row = 0; row < g->rhythm.cell_height; ++row, p += g->view->stride) {
        for (size_t at = 0; 2U * at < last + HALF; at += HALF) {
            const __m256i bytes = _mm256_and_si256(load_ends(p, at, last), kept);
            sums = _mm256_xor_si256(_mm256_xor_si256(sums, bytes), _mm256_srli_epi32(sums, 15));
            sums = _mm256_mullo_epi32(sums, factor);
        }
    }
    uint64_t parts[4];
    _mm256_storeu_si256((__m256i *)(void *)parts, sums);
    uint64_t hash = 0;
    for (uint32_t i = 0; i < 4U; ++i) {
        hash = (hash ^ hash >> 32U ^ parts[i]) * UINT64_C(0x9E3779B97F4A7C15);
    }
    return ((hash ^ hash >> 32U) & kept_bits) | is_hash;
}

TIT_AVX2 static bool is_same_cell_avx2(const tit_grid *g, const uint8_t *a, const uint8_t *b) {
    const __m256i kept = _mm256_set1_epi64x((long long)~ignored_bits(g->view));
    const size_t last = (size_t)g->rhythm.cell_width * g->view->bytes - HALF;
    __m256i unlike = _mm256_setzero_si256();
    for (uint32_t row = 0; row < g->rhythm.cell_height; ++row, a += g->view->stride, b += g->view->stride) {
        for (size_t at = 0; 2U * at < last + HALF; at += HALF) {
            unlike = _mm256_or_si256(unlike, _mm256_xor_si256(load_ends(a, at, last), load_ends(b, at, last)));
        }
    }
    return _mm256_testz_si256(unlike, kept) != 0;
}
#endif

static uint64_t hash_of(const tit_grid *g, const uint8_t *p, uint32_t base) {
#if TIT_VECTORS
    if (g->has_long_vectors) {
        return hash_cell_avx2(g, p, base);
    }
#endif
    return hash_cell(g, p, base);
}

static bool are_same(const tit_grid *g, const uint8_t *a, const uint8_t *b) {
#if TIT_VECTORS
    if (g->has_long_vectors) {
        return is_same_cell_avx2(g, a, b);
    }
#endif
    return is_same_cell(g, a, b);
}

/* Some bits of a row of a map, up to 64 from a pixel on. */
static uint64_t bits_at(const uint64_t *row, uint32_t x, uint32_t count) {
    const uint32_t bit = x % 64U;
    uint64_t bits = row[x / 64U] >> bit;
    if (bit + count > 64U) {
        bits |= row[x / 64U + 1U] << (64U - bit);
    }
    return bits & (~UINT64_C(0) >> (64U - count));
}

/* Lent memory with the same bits as a row of the maps: the pixels of some rows that are like the one above. */
static void find_even(const tit_maps *maps, uint32_t y, uint32_t rows, uint64_t *even) {
    memset(even, UINT8_MAX, maps->words * sizeof *even);
    for (uint32_t row = 1; row < rows; ++row) {
        const uint64_t *like_up = maps->like_up + (y + row) * maps->words;
        for (size_t i = 0; i < maps->words; ++i) {
            even[i] &= like_up[i];
        }
    }
}

/*
 * Writes a hash for each cell of a line that is not blank, and 0 for the others. The row above the letters shows on
 * which colour a cell stands. Where letters reach into it, that is taken to be the colour of the cell before.
 */
static void read_line(const grid_work *w, uint32_t line, uint64_t *even) {
    const tit_grid *g = w->g;
    const tit_rhythm *r = &g->rhythm;
    const uint32_t y = r->y + line * r->cell_height;
    const uint64_t *like_left = w->maps->like_left + y * w->maps->words;
    const uint64_t all = ~UINT64_C(0) >> (64U - r->cell_width);
    uint64_t *numbers = g->numbers + (size_t)line * g->columns;
    uint32_t *bases = g->bases + (size_t)line * g->columns;
    find_even(w->maps, y, r->cell_height, even);
    for (uint32_t i = 0; i < r->pane_count; ++i) {
        uint32_t base = common_base(g, &r->panes[i], y);
        for (uint32_t c = 0; c < r->panes[i].columns; ++c) {
            const uint32_t x = r->panes[i].x + c * r->cell_width;
            const uint32_t corner = tit_view_pixel(g->view, x, y);
            const bool is_top_even = (bits_at(like_left, x, r->cell_width) | 1U) == all;
            base = is_top_even ? corner : base;
            bases[c] = base;
            if (!is_top_even || bits_at(even, x, r->cell_width) != all) {
                numbers[c] = hash_of(g, cell_at(g, x, y), base);
            }
        }
        numbers += r->panes[i].columns;
        bases += r->panes[i].columns;
    }
    w->is_read[line] = 1U;
}

/* Finds the box of what is not the base. */
static void measure_cell(const tit_grid *g, tit_grid_cell *cell) {
    cell->left = (uint16_t)g->rhythm.cell_width;
    cell->top = (uint16_t)g->rhythm.cell_height;
    for (uint32_t y = 0; y < g->rhythm.cell_height; ++y) {
        for (uint32_t x = 0; x < g->rhythm.cell_width; ++x) {
            if (tit_view_pixel(g->view, cell->x + x, cell->y + y) != cell->base) {
                cell->left = (x < cell->left) ? (uint16_t)x : cell->left;
                cell->end = (x >= cell->end) ? (uint16_t)(x + 1U) : cell->end;
                cell->top = (y < cell->top) ? (uint16_t)y : cell->top;
                cell->bottom = (uint16_t)(y + 1U);
                cell->ink += 1U;
            }
        }
    }
}

/* Gives a cell the number of the one before it that is the same, or a new one. 0 when there are too many. */
static uint32_t number_cell(tit_grid *g, uint64_t hash, uint32_t x, uint32_t y, uint32_t base) {
    const uint32_t mask = (uint32_t)(UINT64_C(1) << (64U - g->slot_shift)) - 1U;
    uint32_t slot = tit_slot(hash, g->slot_shift);
    for (; g->slots[slot] != 0U; slot = (slot + 1U) & mask) {
        const tit_grid_cell *other = &g->cells[g->slots[slot]];
        if (other->hash == hash && other->base == base &&
            are_same(g, cell_at(g, x, y), cell_at(g, other->x, other->y))) {
            return g->slots[slot];
        }
    }
    if (g->cell_count > mask / 2U) {
        return 0U;
    }
    tit_grid_cell *cells = tit_grow(g->cells, &g->cell_capacity, g->cell_count + 1U, sizeof *cells);
    if (cells == NULL) {
        return 0U;
    }
    g->cells = cells;
    cells[g->cell_count] = (tit_grid_cell){.hash = hash, .x = x, .y = y, .base = base};
    g->slots[slot] = g->cell_count;
    return g->cell_count++;
}

/* Turns the hashes of a line into numbers and counts the cells that are not blank. */
static bool number_line(tit_grid *g, uint32_t line, uint32_t *inked) {
    const tit_rhythm *r = &g->rhythm;
    const uint32_t y = r->y + line * r->cell_height;
    size_t at = (size_t)line * g->columns;
    for (uint32_t i = 0; i < r->pane_count; ++i) {
        for (uint32_t c = 0; c < r->panes[i].columns; ++c, ++at) {
            *inked += (g->numbers[at] != 0U) ? 1U : 0U;
            if ((g->numbers[at] & is_hash) == 0U) {
                continue; /* blank, or has its number */
            }
            const uint32_t x = r->panes[i].x + c * r->cell_width;
            const uint32_t number = number_cell(g, g->numbers[at], x, y, g->bases[at]);
            if (number == 0U) {
                return false;
            }
            g->numbers[at] = number;
            g->cells[number].uses += 1U;
        }
    }
    return true;
}

static bool reserve_grid(tit_grid *g) {
    const tit_rhythm *r = &g->rhythm;
    const size_t cells = (size_t)g->columns * r->lines;
    g->slot_shift = tit_slot_shift((cells / 2U > LEAST_SLOTS) ? cells / 2U : LEAST_SLOTS);
    g->is_line_taken = tit_new_zeroed((size_t)r->lines * r->pane_count, 1U);
    g->bases = tit_new((cells + 1U) * sizeof *g->bases);
    g->numbers = tit_new_zeroed(cells + 1U, sizeof *g->numbers);
    g->slots = tit_new_zeroed((size_t)1 << (64U - g->slot_shift), sizeof *g->slots);
    g->cells = tit_grow(NULL, &g->cell_capacity, 1U, sizeof *g->cells);
    if (g->is_line_taken == NULL || g->bases == NULL || g->numbers == NULL || g->slots == NULL || g->cells == NULL) {
        return false;
    }
    g->cells[0] = (tit_grid_cell){0}; /* stands for blank ones */
    g->cell_count = 1U;
    return true;
}

/*
 * Reads some lines from all over the page, every second one first, to see how many cells of the others are still new.
 * That says more than how many are in all of them, as the first lines have to bring the alphabet.
 */
static bool try_lines(grid_work *w, uint64_t *even) {
    tit_grid *g = w->g;
    const uint32_t lines = g->rhythm.lines;
    const uint32_t tried = (lines < TRIED_LINES) ? lines : TRIED_LINES;
    const uint32_t half = (tried + 1U) / 2U;
    uint32_t known = 0;
    uint32_t first_inked = 0;
    uint32_t inked = 0;
    for (uint32_t i = 0; i < tried; ++i) {
        const uint32_t line = line_of((i < half) ? 2U * i : 2U * (i - half) + 1U, tried, lines);
        if (i == half) {
            known = g->cell_count;
            first_inked = inked;
            const uint64_t expected = (uint64_t)inked * lines / half;
            if (known > inked / 2U || count_full_cells(g) > expected / MOST_FULL) {
                return false;
            }
        }
        read_line(w, line, even);
        if (!number_line(g, line, &inked)) {
            return false;
        }
    }
    const uint32_t late_inked = inked - first_inked;
    return late_inked >= LEAST_CELLS && g->cell_count - known <= late_inked / MOST_NEW;
}

static void read_lines(void *context, uint32_t worker, uint32_t index) {
    const grid_work *w = context;
    (void)worker;
    const uint32_t lines = w->g->rhythm.lines;
    const uint32_t end = ((index + 1U) * LINES_AT_ONCE < lines) ? (index + 1U) * LINES_AT_ONCE : lines;
    uint64_t *even = tit_new(w->maps->words * sizeof *even);
    for (uint32_t line = index * LINES_AT_ONCE; even != NULL && line < end; ++line) {
        if (w->is_read[line] == 0U) {
            read_line(w, line, even);
        }
    }
    tit_drop(even);
}

/*
 * Leaves out the lines that are better seen in another way. Cells that come nowhere else are a title, a picture, or
 * letters that stand elsewhere. Where most pixels are ink, the base was no ground. False if much is left out: then the
 * letters there would have to be written once more.
 */
static bool choose_lines(tit_grid *g) {
    const tit_rhythm *r = &g->rhythm;
    const uint64_t *numbers = g->numbers;
    uint32_t taken = 0;
    uint32_t left_out = 0;
    for (uint32_t i = 0; i < r->lines * r->pane_count; ++i) {
        const uint32_t columns = r->panes[i % r->pane_count].columns;
        uint32_t inked = 0;
        uint64_t alone = 0;
        uint64_t letters = 0;
        uint64_t ink = 0;
        for (uint32_t c = 0; c < columns; ++c) {
            const tit_grid_cell *cell = &g->cells[numbers[c]];
            inked += (numbers[c] != 0U) ? 1U : 0U;
            alone += (cell->uses == 1U) ? cell->ink : 0U;
            letters += (c == 0U || numbers[c] != numbers[c - 1U]) ? cell->ink : 0U; /* not the edge of a bar */
            ink += cell->ink;
        }
        const uint64_t pixels = (uint64_t)inked * r->cell_width * r->cell_height;
        g->is_line_taken[i] = inked > 0U && ink * MOST_INK <= pixels && alone * MOST_ALONE <= letters;
        taken += (g->is_line_taken[i] != 0U) ? inked : 0U;
        left_out += (g->is_line_taken[i] == 0U) ? inked : 0U;
        numbers += columns;
    }
    return left_out <= taken / MOST_LEFT_OUT;
}

static void set_bits(uint64_t *row, uint32_t x, uint32_t end) {
    for (; x < end; x = (x / 64U + 1U) * 64U) {
        const uint64_t behind = (end - x / 64U * 64U < 64U) ? ~UINT64_C(0) << (end % 64U) : 0U;
        row[x / 64U] |= ~UINT64_C(0) << (x % 64U) & ~behind;
    }
}

static void clear_bit(uint64_t *row, uint32_t x) {
    row[x / 64U] &= ~(UINT64_C(1) << (x % 64U));
}

/*
 * Makes the cells of the lines that are taken look like their bases, which are even, in the maps. Two rows of the maps
 * are lent: the pixels of a pane, and those among them that are like their left neighbour.
 */
static void hide_lines(const tit_grid *g, const tit_maps *maps, uint64_t *own) {
    const tit_rhythm *r = &g->rhythm;
    const uint32_t *bases = g->bases;
    uint64_t *links = own + maps->words;
    for (uint32_t i = 0; i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t end = pane->x + pane->columns * r->cell_width;
        const uint32_t top = r->y + i / r->pane_count * r->cell_height;
        if (g->is_line_taken[i] != 0U) {
            memset(own, 0, 2U * maps->words * sizeof *own);
            set_bits(own, pane->x, end);
            set_bits(links, pane->x, end);
            for (uint32_t c = 0; c < pane->columns; ++c) {
                if (c == 0U || bases[c] != bases[c - 1U]) {
                    clear_bit(links, pane->x + c * r->cell_width);
                }
            }
            if (end < g->view->width) {
                own[end / 64U] |= UINT64_C(1) << (end % 64U); /* what comes behind is not like the pane */
            }
        }
        for (uint32_t y = top; g->is_line_taken[i] != 0U && y < top + r->cell_height; ++y) {
            uint64_t *like_left = maps->like_left + y * maps->words;
            for (size_t k = pane->x / 64U; k < maps->words; ++k) {
                like_left[k] = (like_left[k] & ~own[k]) | links[k];
            }
        }
        bases += pane->columns;
    }
}

bool tit_find_grid(tit_grid *g, tit_pool *pool, const tit_maps *maps, const tit_view *view) {
    g->view = view;
    if (!tit_find_rhythm(&g->rhythm, maps, view->width)) {
        return true;
    }
    const uint32_t lines = g->rhythm.lines;
#if TIT_VECTORS
    g->has_long_vectors = tit_cpu_has_vectors() && g->rhythm.cell_width * view->bytes >= HALF;
#endif
    if (!settle_panes(g) || (uint64_t)g->columns * lines > MOST_CELLS) {
        return true;
    }
    grid_work w = {.g = g, .maps = maps, .is_read = tit_new_zeroed(lines, 1U)};
    uint64_t *even = tit_new(2U * maps->words * sizeof *even);
    const bool ok = reserve_grid(g) && w.is_read != NULL && even != NULL;
    if (ok && try_lines(&w, even)) {
        tit_pool_run(pool, (lines + LINES_AT_ONCE - 1U) / LINES_AT_ONCE, read_lines, &w);
        uint32_t inked = 0;
        bool fits = true;
        for (uint32_t i = 0; fits && i < lines; ++i) {
            fits = w.is_read[i] != 0U && number_line(g, i, &inked);
        }
        for (uint32_t i = 1; fits && i < g->cell_count; ++i) {
            measure_cell(g, &g->cells[i]);
        }
        g->is_taken = fits && choose_lines(g);
        if (g->is_taken) {
            hide_lines(g, maps, even);
        }
    }
    tit_drop(w.is_read);
    tit_drop(even);
    return ok;
}

void tit_lay_grid(const tit_grid *g, const tit_maps *maps) {
    const tit_rhythm *r = &g->rhythm;
    for (uint32_t i = 0; g->is_taken && i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t top = r->y + i / r->pane_count * r->cell_height;
        for (uint32_t y = top; g->is_line_taken[i] != 0U && y < top + r->cell_height; ++y) {
            set_bits(maps->ground + y * maps->words, pane->x, pane->x + pane->columns * r->cell_width);
        }
    }
}

bool tit_grid_begins(const tit_grid *g, uint32_t x, uint32_t y, uint32_t *colour) {
    const tit_rhythm *r = &g->rhythm;
    if (!g->is_taken || y < r->y || y >= r->y + r->lines * r->cell_height) {
        return false;
    }
    const uint32_t line = (y - r->y) / r->cell_height;
    const uint32_t *bases = g->bases + (size_t)line * g->columns;
    for (uint32_t i = 0; i < r->pane_count && r->panes[i].x <= x; bases += r->panes[i++].columns) {
        const uint32_t column = (x - r->panes[i].x) / r->cell_width;
        const bool is_begin = (x - r->panes[i].x) % r->cell_width == 0U && column < r->panes[i].columns;
        if (is_begin && g->is_line_taken[(size_t)line * r->pane_count + i] != 0U) {
            *colour = bases[column];
            return true;
        }
    }
    return false;
}

bool tit_grid_is_covered(const tit_grid *g, const tit_regions *regions) {
    const tit_rhythm *r = &g->rhythm;
    for (uint32_t i = 0; g->is_taken && i < r->lines * r->pane_count; ++i) {
        const tit_pane *pane = &r->panes[i % r->pane_count];
        const uint32_t y = r->y + i / r->pane_count * r->cell_height;
        for (uint32_t k = 0; g->is_line_taken[i] != 0U && k < regions->count; ++k) {
            const tit_region *over = &regions->items[k];
            if (over->x < pane->x + pane->columns * r->cell_width && pane->x < over->x + over->width &&
                over->y < y + r->cell_height && y < over->y + over->height) {
                return true;
            }
        }
    }
    return false;
}

void tit_free_grid(tit_grid *g) {
    tit_drop(g->is_line_taken);
    tit_drop(g->bases);
    tit_drop(g->numbers);
    tit_drop(g->cells);
    tit_drop(g->slots);
    tit_drop(g->strips);
    *g = (tit_grid){0};
}
