#include "prefix_code.h"

#include <stdbool.h>
#include <stdlib.h>

static int by_frequency(const void *a, const void *b) {
    uint64_t left = *(const uint64_t *)a;
    uint64_t right = *(const uint64_t *)b;
    return (left > right) - (left < right);
}

/* Merges the two lightest nodes until one is left, then moves leaves below max_bits until the lengths make a code. */
void tit_prefix_assign_lengths(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, tit_prefix_code *codes,
                               tit_prefix_scratch scratch) {
    uint64_t *leaves = scratch.leaves; /* frequency above, symbol below */
    uint64_t *weight = scratch.weight;
    uint16_t *parent = scratch.parent;
    uint16_t *depth = scratch.depth;
    uint32_t used = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        codes[s] = (tit_prefix_code){0};
        if (freq[s] != 0U) {
            leaves[used++] = ((uint64_t)freq[s] << 16U) | s;
        }
    }
    if (used < 2U) {
        return;
    }
    qsort(leaves, used, sizeof *leaves, by_frequency);

    uint32_t leaf = 0;
    uint32_t node = 0;
    for (uint32_t made = 0; made + 1U < used; ++made) {
        weight[made] = 0;
        for (int side = 0; side < 2; ++side) {
            bool take_leaf = leaf < used && (node >= made || (leaves[leaf] >> 16U) <= weight[node]);
            weight[made] += take_leaf ? leaves[leaf] >> 16U : weight[node];
            parent[take_leaf ? leaf : used + node] = (uint16_t)(used + made);
            if (take_leaf) {
                leaf += 1U;
            } else {
                node += 1U;
            }
        }
    }

    uint32_t count[TIT_PREFIX_MAX_BITS + 1] = {0};
    depth[2U * used - 2U] = 0;
    for (uint32_t n = 2U * used - 2U; n-- > 0U;) {
        depth[n] = (uint16_t)(depth[parent[n]] + 1U);
        if (n < used) {
            count[(depth[n] < max_bits) ? depth[n] : max_bits] += 1U;
        }
    }
    uint32_t total = 0;
    for (uint32_t bits = 1; bits <= max_bits; ++bits) {
        total += count[bits] << (max_bits - bits);
    }
    for (; total > 1U << max_bits; --total) {
        uint32_t bits = max_bits - 1U;
        while (count[bits] == 0U) {
            bits -= 1U;
        }
        count[bits] -= 1U;
        count[bits + 1U] += 2U;
        count[max_bits] -= 1U;
    }
    uint32_t next = 0;
    for (uint32_t bits = max_bits; bits > 0U; --bits) {
        for (uint32_t i = 0; i < count[bits]; ++i) {
            codes[leaves[next++] & 0xFFFFU].len = (uint16_t)bits;
        }
    }
}

void tit_prefix_assign_bits(tit_prefix_code *codes, uint32_t symbols) {
    uint32_t count[TIT_PREFIX_MAX_BITS + 1] = {0};
    for (uint32_t s = 0; s < symbols; ++s) {
        count[codes[s].len] += 1U;
    }
    count[0] = 0;
    uint32_t next[TIT_PREFIX_MAX_BITS + 1] = {0};
    for (uint32_t bits = 1; bits <= TIT_PREFIX_MAX_BITS; ++bits) {
        next[bits] = (next[bits - 1U] + count[bits - 1U]) << 1U;
    }
    for (uint32_t s = 0; s < symbols; ++s) {
        uint32_t code = next[codes[s].len]++;
        uint32_t reversed = 0;
        for (uint32_t i = 0; i < codes[s].len; ++i) {
            reversed = (reversed << 1U) | ((code >> i) & 1U);
        }
        codes[s].bits = (uint16_t)reversed;
    }
}
