#include "rhythm.h"

#include <string.h>

#include "cpu.h"
#include "memory.h"

enum {
    LEAST_HEIGHT = 10, /* of a cell */
    LEAST_WIDTH = 5,
    LEAST_LINES = 8,
    LEAST_PANE = 128, /* pixels */
    SEEN_ROWS = 1024, /* in the middle of a page */
    SEEN_LINES = 31, /* as many as COUNT_BITS can count */
    COUNT_BITS = 5,
    THOUSAND = 1000,
    LANES = 8, /* a divisor of the most a cell may measure */
    LEAST_BEAT = 100, /* of a thousand parts of what tells rows apart, that the place within a line explains */
    MOST_INK = 930, /* in the blankest column of cells, in thousandths of what other columns have */
    BLANK_ROWS = 3, /* above and below the blankest one, where a line may begin */
    SAME_BEAT = 100, /* thousandths between a cell and two of them that say nothing */
};

/* All of this is compiled twice, once for long vectors. */
#define ALWAYS static inline __attribute__((always_inline))

/* How well a steady distance explains some counts, and where the lowest of them are. */
typedef struct beat {
    uint32_t size;
    uint32_t phase;
    uint32_t strength; /* in thousandths */
} beat;

/*
 * The counts that are a whole number of sizes apart are summed up. This goes in steps of LANES, so that up to that many
 * counts behind the last one are read, and sums behind the size are written, which mean nothing.
 */
ALWAYS void fold(const uint8_t *counts, uint32_t count, uint32_t size, uint32_t *sums) {
    const uint32_t times = count / size;
    for (uint32_t i = 0; i < size; i += LANES) {
        const uint8_t *from = counts + i;
        uint32_t lanes[LANES] = {0};
        for (uint32_t n = times; n > 0U; --n, from += size) {
            for (uint32_t k = 0; k < LANES; ++k) {
                lanes[k] += from[k];
            }
        }
        memcpy(sums + i, lanes, sizeof lanes);
    }
}

ALWAYS uint32_t lowest(const uint32_t *sums, uint32_t size) {
    uint32_t at = 0;
    for (uint32_t i = 1; i < size; ++i) {
        at = (sums[i] < sums[at]) ? i : at;
    }
    return at;
}

/* squares are those of all counts, summed up. Longer sizes fit what is there by chance better, which is taken off. */
ALWAYS beat measure(const uint8_t *counts, uint32_t count, uint64_t squares, uint32_t size) {
    uint32_t sums[TIT_MOST_CELL_HEIGHT];
    const uint32_t times = count / size;
    fold(counts, count, size, sums);
    uint64_t sum = 0;
    uint64_t folded = 0;
    for (uint32_t i = 0; i < size; ++i) {
        sum += sums[i];
        folded += (uint64_t)sums[i] * sums[i];
    }
    for (uint32_t i = times * size; i < count; ++i) {
        squares -= (uint64_t)counts[i] * counts[i];
    }
    const uint64_t spread = squares * times * size - sum * sum;
    const uint32_t explained = (spread > 0U) ? (uint32_t)((folded * size - sum * sum) * THOUSAND / spread) : 0U;
    const uint32_t chance = size * THOUSAND / count;
    return (beat){
        .size = size,
        .phase = lowest(sums, size),
        .strength = (explained > chance) ? explained - chance : 0U,
    };
}

/*
 * Lines are often parted by some blank rows. Where a line has another ground than the one above it, whole stretches
 * change their colour from one row to the next, and that is where lines begin. Returns the row within the counted ones.
 */
ALWAYS uint32_t begin_of_line(const tit_maps *maps, uint32_t first, uint32_t rows, const uint8_t *counts,
                              const beat *lines) {
    uint32_t sums[TIT_MOST_CELL_HEIGHT] = {0};
    uint32_t turns[TIT_MOST_CELL_HEIGHT] = {0};
    const uint32_t size = lines->size;
    fold(counts, rows, size, sums);
    const uint32_t blank = sums[lines->phase] + rows / size / 4U;
    const size_t words = maps->words;
    for (uint32_t y = 0; y < rows; ++y) {
        if (sums[y % size] > blank) {
            continue;
        }
        const uint64_t *like_left = maps->like_left + (first + y) * words;
        const uint64_t *like_up = maps->like_up + (first + y) * words;
        uint64_t turned = 0;
        for (size_t i = 0; i < words; ++i) {
            const uint64_t kept = ~like_left[i] | like_up[i]; /* a byte is 0 where eight pixels turned */
            turned += (uint64_t)(((kept - UINT64_C(0x0101010101010101)) & ~kept & UINT64_C(0x8080808080808080)) != 0U);
        }
        turns[y % size] += (uint32_t)turned;
    }
    uint32_t best = lines->phase;
    for (uint32_t i = size - BLANK_ROWS; i <= size + BLANK_ROWS; ++i) {
        const uint32_t at = (lines->phase + i) % size;
        const bool is_higher = (first + at) % size < (first + best) % size; /* which leaves less above the first line */
        if (sums[at] <= blank && (turns[at] > turns[best] || (turns[at] == turns[best] && is_higher))) {
            best = at;
        }
    }
    return best;
}

/* The distance between lines, by how many words of each row hold a change. */
ALWAYS bool find_lines(tit_rhythm *r, const tit_maps *maps, uint8_t *counts) {
    const uint32_t rows = (maps->height < SEEN_ROWS) ? maps->height : SEEN_ROWS;
    const uint32_t first = (maps->height - rows) / 2U;
    const size_t words = (maps->words < UINT8_MAX) ? maps->words : UINT8_MAX;
    uint64_t squares = 0;
    for (uint32_t y = 0; y < rows; ++y) {
        const uint64_t *like_left = maps->like_left + (first + y) * maps->words;
        uint64_t even = 0;
        for (size_t i = 0; i < words; ++i) {
            even += (uint64_t)(like_left[i] == ~UINT64_C(0));
        }
        counts[y] = (uint8_t)(words - even);
        squares += (words - even) * (words - even);
    }
    beat best = {0};
    beat beats[TIT_MOST_CELL_HEIGHT + 1];
    for (uint32_t size = LEAST_HEIGHT; size <= TIT_MOST_CELL_HEIGHT && size * LEAST_LINES <= rows; ++size) {
        beats[size] = measure(counts, rows, squares, size);
        best = (beats[size].strength > best.strength) ? beats[size] : best;
    }
    if (best.strength < LEAST_BEAT) {
        return false;
    }
    for (uint32_t size = LEAST_HEIGHT; size < best.size; ++size) { /* some lines at once are as steady */
        if (best.size % size == 0U && beats[size].strength + best.strength / 4U >= best.strength) {
            best = beats[size];
        }
    }
    r->cell_height = best.size;
    r->y = (first + begin_of_line(maps, first, rows, counts, &best)) % best.size;
    r->lines = (maps->height - r->y) / best.size;
    return r->lines >= LEAST_LINES;
}

/* Adds one to the counts of all pixels whose bits are set. A count lies in COUNT_BITS rows, the lowest bit first. */
ALWAYS void count_bits(uint64_t *restrict planes, uint64_t *restrict bits, size_t words) {
    for (uint32_t i = 0; i < COUNT_BITS; ++i, planes += words) {
        for (size_t k = 0; k < words; ++k) {
            const uint64_t carry = planes[k] & bits[k];
            planes[k] ^= bits[k];
            bits[k] = carry;
        }
    }
}

/* Writes the counts, for whole words. */
ALWAYS void read_counts(const uint64_t *planes, size_t words, uint8_t *counts) {
    for (size_t at = 0; at < words * 8U; ++at, counts += 8) {
        uint64_t eight = 0; /* counts, a byte for each */
        for (uint32_t i = 0; i < COUNT_BITS; ++i) {
            const uint64_t bits = planes[i * words + at / 8U] >> (at % 8U * 8U) & 0xFFU;
            const uint64_t apart = bits * UINT64_C(0x0101010101010101) & UINT64_C(0x8040201008040201);
            eight |= ((apart + UINT64_C(0x7F7F7F7F7F7F7F7F)) >> 7U & UINT64_C(0x0101010101010101)) << i;
        }
        for (uint32_t k = 0; k < 8U; ++k) {
            counts[k] = (uint8_t)(eight >> (8U * k));
        }
    }
}

/*
 * Counts for each column in how many of some lines it is not even all the way down, and in how many there is an edge in
 * the first row, which is blank between lines. A row of the maps is lent.
 */
ALWAYS uint32_t look_at_lines(const tit_rhythm *r, const tit_maps *maps, uint64_t *ink, uint64_t *edges,
                              uint64_t *restrict uneven) {
    const uint32_t seen = (r->lines < SEEN_LINES) ? r->lines : SEEN_LINES;
    const size_t words = maps->words;
    for (uint32_t i = 0; i < seen; ++i) {
        const uint32_t line = (uint32_t)((2U * (uint64_t)i + 1U) * r->lines / (2U * seen));
        const uint32_t y = r->y + line * r->cell_height;
        for (size_t k = 0; k < words; ++k) {
            uneven[k] = 0;
        }
        for (uint32_t row = 1; row < r->cell_height; ++row) {
            const uint64_t *like_up = maps->like_up + (y + row) * words;
            for (size_t k = 0; k < words; ++k) {
                uneven[k] |= ~like_up[k];
            }
        }
        count_bits(ink, uneven, words);
        for (size_t k = 0; k < words; ++k) {
            uneven[k] = ~maps->like_left[y * words + k];
        }
        count_bits(edges, uneven, words);
    }
    return seen;
}

ALWAYS void find_panes(tit_rhythm *r, const uint8_t *edges, uint32_t seen, uint32_t width) {
    uint32_t start = 0;
    r->pane_count = 0;
    for (uint32_t x = 1; x <= width; ++x) {
        if (x < width && edges[x] * 4U < seen * 3U) {
            continue;
        }
        if (x - start >= LEAST_PANE && r->pane_count < TIT_MOST_PANES) {
            r->panes[r->pane_count++] = (tit_pane){.x = start, .columns = x - start};
        }
        start = x;
    }
}

/* The ink in the blankest columns of cells this wide, over all panes, in thousandths of the average. */
ALWAYS uint32_t weigh_width(const tit_rhythm *r, const uint8_t *ink, uint32_t size) {
    uint64_t least = 0;
    uint64_t average = 0;
    for (uint32_t i = 0; i < r->pane_count; ++i) {
        uint32_t sums[TIT_MOST_CELL_WIDTH];
        fold(ink + r->panes[i].x, r->panes[i].columns, size, sums);
        uint64_t all = 0;
        for (uint32_t k = 0; k < size; ++k) {
            all += sums[k];
        }
        least += sums[lowest(sums, size)];
        average += all / size;
    }
    return (average > 0U) ? (uint32_t)(least * THOUSAND / average) : THOUSAND;
}

/*
 * Ink in the blankest column hangs together with the letter on one side of it. That is where the next column has more,
 * and the border between two cells is on the other side.
 */
ALWAYS uint32_t begin_of_cell(const uint32_t *sums, uint32_t size) {
    const uint32_t blank = lowest(sums, size);
    const uint32_t before = sums[(blank + size - 1U) % size];
    const uint32_t behind = sums[(blank + 1U) % size];
    return (behind < before) ? (blank + 1U) % size : blank;
}

ALWAYS bool find_columns(tit_rhythm *r, const uint8_t *ink) {
    const uint32_t narrow = (r->cell_height / 3U > LEAST_WIDTH) ? r->cell_height / 3U : LEAST_WIDTH;
    uint32_t best = THOUSAND;
    for (uint32_t size = narrow; size <= r->cell_height * 2U / 3U && size <= TIT_MOST_CELL_WIDTH; ++size) {
        const uint32_t share = weigh_width(r, ink, size);
        const bool is_double = r->cell_width > 0U && size % r->cell_width == 0U && share + SAME_BEAT > best;
        if (share < best && !is_double) {
            best = share;
            r->cell_width = size;
        }
    }
    if (best > MOST_INK) {
        return false;
    }
    for (uint32_t i = 0; i < r->pane_count; ++i) {
        uint32_t sums[TIT_MOST_CELL_WIDTH];
        tit_pane *pane = &r->panes[i];
        fold(ink + pane->x, pane->columns, r->cell_width, sums);
        const uint32_t phase = begin_of_cell(sums, r->cell_width);
        pane->x += phase;
        pane->columns = (pane->columns - phase) / r->cell_width;
    }
    return true;
}

ALWAYS bool find_rhythm(tit_rhythm *found, const tit_maps *maps, uint32_t width) {
    *found = (tit_rhythm){0};
    if (width < LEAST_PANE || maps->height < LEAST_LINES * LEAST_HEIGHT) {
        return false;
    }
    uint8_t *counts = tit_new_zeroed(((width > SEEN_ROWS) ? width + 63U : SEEN_ROWS) + LANES, 1U);
    if (counts == NULL || !find_lines(found, maps, counts)) {
        tit_drop(counts);
        return false;
    }
    uint64_t *planes = tit_new_zeroed(maps->words * (2U * COUNT_BITS + 1U), sizeof *planes);
    bool ok = planes != NULL;
    if (ok) {
        uint64_t *edges = planes + maps->words * COUNT_BITS;
        const uint32_t seen = look_at_lines(found, maps, planes, edges, edges + maps->words * COUNT_BITS);
        read_counts(edges, maps->words, counts);
        find_panes(found, counts, seen, width);
        read_counts(planes, maps->words, counts);
        ok = found->pane_count > 0U && find_columns(found, counts);
    }
    tit_drop(planes);
    tit_drop(counts);
    return ok;
}

#if TIT_X86
TIT_AVX2 static bool find_rhythm_avx2(tit_rhythm *found, const tit_maps *maps, uint32_t width) {
    return find_rhythm(found, maps, width);
}
#endif

bool tit_find_rhythm(tit_rhythm *found, const tit_maps *maps, uint32_t width) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        return find_rhythm_avx2(found, maps, width);
    }
#endif
    return find_rhythm(found, maps, width);
}
