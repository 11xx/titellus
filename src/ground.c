#include "ground.h"

#include <string.h>

/* Spreads the set pixels of a row over all that are connected with them by equal neighbours. */
static void fill_row(uint64_t *row, const uint64_t *like_left, size_t words) {
    uint64_t carry = 0;
    for (size_t i = 0; i < words; ++i) {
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
        if (set != 0U && set != ~UINT64_C(0)) {
            for (uint32_t step = 1; step < 64U; step *= 2U) {
                set |= links & set >> step;
                links &= links >> step;
            }
        }
        row[i] = set;
        next_row = set;
    }
}

/* Marks the runs that fill whole blocks. */
static void seed_rows(const tit_maps *maps, uint32_t first, uint32_t last, uint64_t *rows) {
    const size_t words = maps->words;
    for (uint32_t y = first; y < last; ++y) {
        const uint64_t *links = maps->like_left + y * words;
        uint64_t *row = rows + (size_t)(y - first) * words;
        for (size_t i = 0; i < words; ++i) {
            const uint64_t low = UINT64_C(0xFFFFFFFF);
            row[i] = (((links[i] & low) == low) ? low : 0U) | ((links[i] >> 32U == low) ? low << 32U : 0U);
        }
    }
    for (uint32_t top = first / TIT_GROUND_BLOCK * TIT_GROUND_BLOCK;
         top + TIT_GROUND_BLOCK <= maps->height && top < last; top += TIT_GROUND_BLOCK) {
        const uint32_t from = (top < first) ? first : top;
        const uint32_t to = (top + TIT_GROUND_BLOCK > last) ? last : top + TIT_GROUND_BLOCK;
        for (size_t i = 0; i < words; ++i) {
            uint64_t all = ~UINT64_C(0);
            for (uint32_t y = top; y < top + TIT_GROUND_BLOCK && all != 0U; ++y) {
                all &= maps->like_up[y * words + i];
            }
            for (uint32_t y = from; y < to && all != 0U; ++y) {
                rows[(y - first) * words + i] |= all;
            }
        }
    }
}

size_t tit_ground_scratch(const tit_maps *maps, uint32_t rows) {
    return maps->words * (rows + 2U * (size_t)TIT_GROUND_REACH);
}

void tit_find_ground(const tit_maps *maps, uint32_t first, uint32_t last, uint64_t *scratch) {
    const size_t words = maps->words;
    const uint32_t from = (first > TIT_GROUND_REACH) ? first - TIT_GROUND_REACH : 0U;
    const uint32_t to = (maps->height - last > TIT_GROUND_REACH) ? last + TIT_GROUND_REACH : maps->height;
    const uint32_t count = to - from;
    seed_rows(maps, from, to, scratch);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t *row = scratch + i * words;
        for (size_t k = 0; k < words && i > 0U; ++k) {
            row[k] |= scratch[(i - 1U) * words + k] & maps->like_up[(from + i) * words + k];
        }
        fill_row(row, maps->like_left + (from + i) * words, words);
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
