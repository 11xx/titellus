#include "sort.h"

#include <string.h>

enum {
    DIGIT_BITS = 8,
    FEW = 24, /* keys that are quicker to insert one by one */
};

static void insert_keys(uint64_t *keys, size_t count, uint64_t mask) {
    for (size_t i = 1; i < count; ++i) {
        const uint64_t key = keys[i];
        size_t at = i;
        for (; at > 0U && (keys[at - 1U] & mask) > (key & mask); --at) {
            keys[at] = keys[at - 1U];
        }
        keys[at] = key;
    }
}

void tit_sort_keys(uint64_t *keys, uint64_t *scratch, size_t count, uint32_t first_bit, uint32_t last_bit) {
    if (count <= FEW) {
        const uint64_t high = (last_bit < 64U) ? (UINT64_C(1) << last_bit) - 1U : UINT64_MAX;
        insert_keys(keys, count, high & ~((UINT64_C(1) << first_bit) - 1U));
        return;
    }
    uint64_t *from = keys;
    uint64_t *to = scratch;
    for (uint32_t shift = first_bit; shift < last_bit; shift += DIGIT_BITS) {
        const uint32_t bits = (last_bit - shift < DIGIT_BITS) ? last_bit - shift : DIGIT_BITS;
        const uint32_t mask = (1U << bits) - 1U;
        size_t starts[1U << DIGIT_BITS] = {0};
        for (size_t i = 0; i < count; ++i) {
            starts[from[i] >> shift & mask] += 1U;
        }
        if (starts[from[0] >> shift & mask] == count) {
            continue;
        }
        size_t sum = 0;
        for (uint32_t d = 0; d <= mask; ++d) {
            const size_t uses = starts[d];
            starts[d] = sum;
            sum += uses;
        }
        for (size_t i = 0; i < count; ++i) {
            to[starts[from[i] >> shift & mask]++] = from[i];
        }
        uint64_t *other = from;
        from = to;
        to = other;
    }
    if (from != keys) {
        memcpy(keys, from, count * sizeof *keys);
    }
}
