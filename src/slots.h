#ifndef TIT_SLOTS_H
#define TIT_SLOTS_H

#include <stddef.h>
#include <stdint.h>

/* Tables of hashes have a power of two of slots. A key goes to the one that its product with a constant begins with. */
static inline uint32_t tit_slot(uint64_t key, uint32_t shift) {
    return (uint32_t)((key * UINT64_C(0x9E3779B97F4A7C15)) >> shift);
}

/* The shift that makes slots of keys: at least as many as there will be entries, but no more than 1 << 24. */
static inline uint32_t tit_slot_shift(size_t entries) {
    uint32_t bits = 8;
    while (bits < 24U && ((size_t)1 << bits) < entries) {
        bits += 1U;
    }
    return 64U - bits;
}

#endif
