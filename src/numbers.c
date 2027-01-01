#include "numbers.h"

#include <string.h>

#include "cpu.h"
#include "indexed.h"

/* All bits when a condition holds. The loops below have no branches, so that compilers can make vector code of them. */
static inline uint16_t mask_of(bool condition) {
    return (uint16_t)(0U - (uint32_t)condition);
}

static inline __attribute__((always_inline)) void
find_numbers(const uint16_t *restrict here, const uint16_t *restrict left, const uint16_t *restrict up,
             const uint16_t *restrict ways, uint16_t start, uint32_t width, uint16_t *restrict numbers) {
    for (uint32_t x = 0; x < width; ++x) {
        const uint16_t from = ways[x] & ((1U << TIT_WAY_BITS) - 1U);
        const uint16_t guess =
            (uint16_t)((start & mask_of(from == TIT_FROM_START)) | (left[x] & mask_of(from == TIT_FROM_LEFT)) |
                       (up[x] & mask_of(from == TIT_FROM_UP)));
        const uint16_t change = (uint16_t)(here[x] - guess); /* two palettes' width fits, with its sign, in 16 bits */
        numbers[x] = (uint16_t)((change << 1U) ^ mask_of(change >> 15U != 0U));
    }
}

/* The same tokens as tit_tokenize with tit_indexed_config, by way of the exponent that a number has as a float. */
static inline __attribute__((always_inline)) void find_symbols(const uint16_t *restrict numbers,
                                                               const uint16_t *restrict ways, uint32_t width,
                                                               uint32_t *restrict wide, tit_symbol *restrict symbols) {
    enum {
        SPLIT = 5,
        BIAS = 127, /* of an exponent */
        HALVES = 22, /* below this many bits; the first of them tells the upper half of a power of two */
    };
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t number = numbers[x];
        const uint32_t is_large = 0U - (uint32_t)(number >> SPLIT != 0U);
        const float as_float = (float)(int32_t)number;
        uint32_t bits;
        memcpy(&bits, &as_float, sizeof bits);
        const uint32_t half = (bits >> HALVES) - 2U * (SPLIT + BIAS);
        const uint32_t extra_bits = ((half >> 1U) + (SPLIT - 2U)) & is_large & 31U;
        const uint32_t large = (1U << SPLIT) + 2U * half + (number & 1U);
        const uint32_t token = (large & is_large) | (number & ~is_large);
        wide[x] = number;
        symbols[x].extra = number >> 1U & ((1U << extra_bits) - 1U);
        symbols[x].tag =
            extra_bits | token << TIT_TOKEN_SHIFT | (uint32_t)(ways[x] >> TIT_WAY_BITS) << TIT_CONTEXT_SHIFT;
    }
}

/* A row with what is to the left of its pixels and above them. */
typedef struct spread_row {
    const uint16_t *up;
    uint16_t left[TIT_MOST_IN_ROW + 1];
} spread_row;

static void spread(spread_row *s, const tit_pixel_row *row) {
    s->left[0] = (row->above != NULL) ? row->above[0] : 0U;
    memcpy(s->left + 1, row->here, (row->width - 1U) * sizeof *s->left);
    s->up = (row->above != NULL) ? row->above : s->left;
}

static inline __attribute__((always_inline)) void number_row(const tit_pixel_row *row, const uint16_t *ways,
                                                             uint32_t start, uint32_t *numbers, tit_symbol *symbols) {
    spread_row s;
    uint16_t narrow[TIT_MOST_IN_ROW];
    spread(&s, row);
    find_numbers(row->here, s.left, s.up, ways, (uint16_t)start, row->width, narrow);
    find_symbols(narrow, ways, row->width, numbers, symbols);
}

#if TIT_X86
TIT_AVX2 static void number_row_avx2(const tit_pixel_row *row, const uint16_t *ways, uint32_t start, uint32_t *numbers,
                                     tit_symbol *symbols) {
    number_row(row, ways, start, numbers, symbols);
}
#endif

void tit_number_row(const tit_pixel_row *row, const uint16_t *ways, uint32_t start, uint32_t *numbers,
                    tit_symbol *symbols) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        number_row_avx2(row, ways, start, numbers, symbols);
        return;
    }
#endif
    number_row(row, ways, start, numbers, symbols);
}

#if TIT_X86
TIT_AVX2 static void make_symbols_avx2(const uint16_t *numbers, const uint16_t *ways, uint32_t count, uint32_t *wide,
                                       tit_symbol *symbols) {
    find_symbols(numbers, ways, count, wide, symbols);
}
#endif

void tit_make_symbols(const uint16_t *numbers, const uint16_t *ways, uint32_t count, tit_symbol *symbols) {
    uint32_t wide[TIT_MOST_IN_ROW]; /* which nobody asks for */
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        make_symbols_avx2(numbers, ways, count, wide, symbols);
        return;
    }
#endif
    find_symbols(numbers, ways, count, wide, symbols);
}

/* The token of tit_indexed_config for each change, as find_symbols has it. */
static inline __attribute__((always_inline)) void
find_tokens(const uint16_t *restrict here, const uint16_t *restrict from, uint32_t width, uint8_t *restrict tokens) {
    enum { SPLIT = 5, BIAS = 127, HALVES = 22 };
    uint16_t numbers[TIT_MOST_IN_ROW];
    for (uint32_t x = 0; x < width; ++x) {
        const uint16_t change = (uint16_t)(here[x] - from[x]);
        numbers[x] = (uint16_t)((change << 1U) ^ mask_of(change >> 15U != 0U));
    }
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t number = numbers[x];
        const uint32_t is_large = 0U - (uint32_t)(number >> SPLIT != 0U);
        const float as_float = (float)(int32_t)number;
        uint32_t bits;
        memcpy(&bits, &as_float, sizeof bits);
        const uint32_t large = (1U << SPLIT) + 2U * ((bits >> HALVES) - 2U * (SPLIT + BIAS)) + (number & 1U);
        tokens[x] = (uint8_t)((large & is_large) | (number & ~is_large));
    }
}

static inline __attribute__((always_inline)) void guess_tokens(const tit_pixel_row *row, uint32_t start,
                                                               uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW]) {
    spread_row s;
    uint16_t starts[TIT_MOST_IN_ROW];
    spread(&s, row);
    for (uint32_t x = 0; x < row->width; ++x) {
        starts[x] = (uint16_t)start;
    }
    find_tokens(row->here, starts, row->width, tokens[0]);
    find_tokens(row->here, s.left, row->width, tokens[1]);
    find_tokens(row->here, s.up, row->width, tokens[2]);
}

#if TIT_X86
TIT_AVX2 static void guess_tokens_avx2(const tit_pixel_row *row, uint32_t start,
                                       uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW]) {
    guess_tokens(row, start, tokens);
}
#endif

void tit_guess_tokens(const tit_pixel_row *row, uint32_t start, uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW]) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        guess_tokens_avx2(row, start, tokens);
        return;
    }
#endif
    guess_tokens(row, start, tokens);
}

uint32_t tit_sum_costs(const tit_symbol *symbols, uint32_t count, const tit_token_costs *costs, uint32_t context,
                       uint32_t sum, uint32_t *spent) {
    for (uint32_t i = 0; i < count; ++i) {
        spent[i] = sum;
        sum += costs[tit_symbol_context(symbols[i]) - context][tit_symbol_token(symbols[i])];
    }
    return sum;
}

/* Those of even areas are all alike, and adding them one by one would wait for each sum in turn. */
void tit_count_symbols(tit_counts *counts, const tit_symbol *symbols, uint32_t count) {
    enum { TOGETHER = 4 };
    uint32_t i = 0;
    for (; i + TOGETHER <= count; i += TOGETHER) {
        const tit_symbol *s = symbols + i;
        const uint32_t tag = s[0].tag;
        if (((tag ^ s[1].tag) | (tag ^ s[2].tag) | (tag ^ s[3].tag)) == 0U) {
            counts->of[tit_symbol_context(s[0])][tit_symbol_token(s[0])] += TOGETHER;
            continue;
        }
        for (uint32_t k = 0; k < TOGETHER; ++k) {
            tit_count_symbol(counts, s[k]);
        }
    }
    for (; i < count; ++i) {
        tit_count_symbol(counts, symbols[i]);
    }
}

void tit_keep_symbols(tit_symbols *s, uint32_t count, const tit_copies *copies, uint32_t distances, uint32_t width,
                      bool copied[TIT_MAX_CONTEXTS]) {
    const tit_symbol *all = s->items + s->count; /* those that are kept never overtake those that are read */
    uint32_t at = 0;
    for (size_t i = 0; i <= copies->count; ++i) {
        const uint32_t next = (i < copies->count) ? copies->items[i].at : count;
        tit_count_symbols(s->counts, all + at, next - at);
        if (i > 0U) {
            memmove(s->items + s->count, all + at, (next - at) * sizeof *all);
        }
        s->count += next - at;
        at = next;
        if (i == copies->count) {
            break;
        }
        const tit_copy *copy = &copies->items[i];
        const uint32_t end = next + copy->length;
        for (uint32_t k = next; copied != NULL && k < end; ++k) {
            copied[tit_symbol_context(all[k])] = true;
        }
        tit_push_copy(s, tit_symbol_context(all[next]), distances, copy->length,
                      tit_distance_code(copy->distance, width));
        at = end;
    }
}
