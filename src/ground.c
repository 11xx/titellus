#include "ground.h"

#include <string.h>

#include "cpu.h"

enum {
    ROW_KINDS = 8, /* of a ruled picture, besides rows like the one above; a line of text has more */
    RULED_WIDTH = 64, /* at least; narrower rows are all alike */
    RULE_ROOM = 8, /* pixels from one change to the next in such a row, on average */
};

/* Spreads the set pixels of a row over all that are connected with them by equal neighbours. */
static inline __attribute__((always_inline)) void fill_row(uint64_t *row, const uint64_t *like_left, size_t words) {
    uint64_t carry = 0;
    for (size_t i = 0; i < words; ++i) {
        if (row[i] == ~UINT64_C(0) || (row[i] | carry) == 0U) { /* nothing to add */
            carry = row[i] >> 63U;
            continue;
        }
        const uint64_t links = like_left[i];
        const uint64_t seeds = (row[i] << 1U | carry) & links;
        /* Adding a seed turns over every link from it to the end of its run. */
        const uint64_t reached = ((links + seeds) ^ links) & links;
        row[i] |= reached | seeds;
        carry = row[i] >> 63U;
    }
    uint64_t next_row = 0;
    uint64_t next_links = 0;
    for (size_t i = words; i-- > 0U;) {
        uint64_t links = like_left[i] >> 1U | next_links << 63U;
        uint64_t set = row[i] | ((next_row & next_links & 1U) << 63U);
        next_links = like_left[i];
        if ((links & set >> 1U & ~set) != 0U) {
            for (uint32_t step = 1; step < 64U; step *= 2U) {
                set |= links & set >> step;
                links &= links >> step;
            }
        }
        row[i] = set;
        next_row = set;
    }
}

/* Marks the runs that fill whole blocks. A row of the maps is lent. */
static inline __attribute__((always_inline)) void seed_rows(const tit_maps *maps, uint32_t first, uint32_t last,
                                                            uint64_t *restrict rows, uint64_t *restrict all) {
    enum { HALF = 32 }; /* bits of a word of the maps; a run is at least as long */
    const size_t words = maps->words;
    for (uint32_t y = first; y < last; ++y) {
        const uint64_t *restrict links = maps->like_left + y * words;
        uint64_t *restrict row = rows + (size_t)(y - first) * words;
        for (size_t i = 0; i < words; ++i) {
            const uint64_t gaps = ~links[i];
            const uint64_t low = (uint64_t)((uint32_t)gaps == 0U) * UINT32_MAX;
            const uint64_t high = (uint64_t)(gaps >> HALF == 0U) * UINT32_MAX;
            row[i] = low | high << HALF;
        }
    }
    for (uint32_t top = first / TIT_GROUND_BLOCK * TIT_GROUND_BLOCK;
         top + TIT_GROUND_BLOCK <= maps->height && top < last; top += TIT_GROUND_BLOCK) {
        const uint32_t from = (top < first) ? first : top;
        const uint32_t to = (top + TIT_GROUND_BLOCK > last) ? last : top + TIT_GROUND_BLOCK;
        memcpy(all, maps->like_up + top * words, words * sizeof *all);
        for (uint32_t y = top + 1U; y < top + TIT_GROUND_BLOCK; ++y) {
            const uint64_t *restrict like_up = maps->like_up + y * words;
            for (size_t i = 0; i < words; ++i) {
                all[i] &= like_up[i];
            }
        }
        for (uint32_t y = from; y < to; ++y) {
            uint64_t *restrict row = rows + (size_t)(y - first) * words;
            for (size_t i = 0; i < words; ++i) {
                row[i] |= all[i];
            }
        }
    }
}

/* Whether a row is like the one above it, and how often its colour changes. */
static bool look_at_row(const tit_maps *maps, uint32_t y, uint32_t *changes) {
    uint64_t all = ~UINT64_C(0);
    *changes = 0;
    for (size_t i = y * maps->words; i < (y + (size_t)1U) * maps->words; ++i) {
        all &= maps->like_up[i];
        *changes += (uint32_t)__builtin_popcountll(~maps->like_left[i]);
    }
    return all == ~UINT64_C(0);
}

static bool is_same_kind(const tit_maps *maps, uint32_t a, uint32_t b) {
    const size_t size = maps->words * sizeof(uint64_t);
    return memcmp(maps->like_up + a * maps->words, maps->like_up + b * maps->words, size) == 0 &&
           memcmp(maps->like_left + a * maps->words, maps->like_left + b * maps->words, size) == 0;
}

bool tit_is_ruled(const tit_maps *maps, uint32_t width) {
    uint32_t kinds[ROW_KINDS];
    uint32_t count = 0;
    uint32_t crossed = 0; /* rows of more than one colour */
    if (width < RULED_WIDTH) {
        return false;
    }
    for (uint32_t y = 0; y < maps->height; ++y) {
        uint32_t changes = 0;
        const bool is_repeated = look_at_row(maps, y, &changes);
        crossed += (changes > 1U) ? 1U : 0U; /* the first pixel counts as one */
        if (is_repeated) {
            continue;
        }
        uint32_t i = 0;
        while (i < count && !is_same_kind(maps, kinds[i], y)) {
            ++i;
        }
        if (i == ROW_KINDS || changes > width / RULE_ROOM + 1U) {
            return false;
        }
        kinds[i] = y;
        count += (i == count) ? 1U : 0U;
    }
    return crossed == 0U || crossed > maps->height / 2U;
}

size_t tit_ground_scratch(const tit_maps *maps, uint32_t rows) {
    return maps->words * (rows + 2U * (size_t)TIT_GROUND_REACH + 1U);
}

static inline __attribute__((always_inline)) void find_ground(const tit_maps *maps, uint32_t first, uint32_t last,
                                                              uint64_t *scratch) {
    const size_t words = maps->words;
    const uint32_t from = (first > TIT_GROUND_REACH) ? first - TIT_GROUND_REACH : 0U;
    const uint32_t to = (maps->height - last > TIT_GROUND_REACH) ? last + TIT_GROUND_REACH : maps->height;
    const uint32_t count = to - from;
    seed_rows(maps, from, to, scratch, scratch + count * words);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t *row = scratch + i * words;
        const uint64_t *above = (i > 0U) ? row - words : row;
        const uint64_t *like_up = maps->like_up + (from + i) * words;
        uint64_t gaps = 0;
        for (size_t k = 0; k < words; ++k) {
            row[k] |= above[k] & like_up[k];
            gaps |= ~row[k];
        }
        if (gaps != 0U) {
            fill_row(row, maps->like_left + (from + i) * words, words);
        }
    }
    for (uint32_t i = count - 1U; i-- > 0U;) {
        uint64_t *row = scratch + i * words;
        uint64_t news = 0;
        for (size_t k = 0; k < words; ++k) {
            const uint64_t more = row[k + words] & maps->like_up[(from + i + 1U) * words + k] & ~row[k];
            row[k] |= more;
            news |= more;
        }
        if (news != 0U) {
            fill_row(row, maps->like_left + (from + i) * words, words);
        }
    }
    memcpy(maps->ground + first * words, scratch + (first - from) * words, (last - first) * words * sizeof *scratch);
}

#if TIT_X86
/* The same with longer vectors. */
TIT_AVX2 static void find_ground_avx2(const tit_maps *maps, uint32_t first, uint32_t last, uint64_t *scratch) {
    find_ground(maps, first, last, scratch);
}
#endif

void tit_find_ground(const tit_maps *maps, uint32_t first, uint32_t last, uint64_t *scratch) {
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        find_ground_avx2(maps, first, last, scratch);
        return;
    }
#endif
    find_ground(maps, first, last, scratch);
}
