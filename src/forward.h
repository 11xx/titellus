#ifndef TIT_FORWARD_H
#define TIT_FORWARD_H

#include "entropy.h"

/*
 * A stream of bits that grows in memory with room for all of it and 8 bytes more. Whole bytes leave at once, so that at
 * most 7 bits wait for the next ones.
 */
typedef struct tit_forward {
    uint8_t *at;
    uint64_t bits;
    uint64_t count;
} tit_forward;

/* Appends up to 56 bits. */
static inline __attribute__((always_inline)) void tit_forward_put(tit_forward *f, uint64_t bits, uint64_t count) {
    f->bits |= bits << f->count;
    f->count += count;
    memcpy(f->at, &f->bits, sizeof f->bits);
    f->at += f->count >> 3U;
    f->bits >>= f->count & 56U;
    f->count &= 7U;
}

/* Appends the stream that began at from to an output with room for it. */
void tit_forward_append(tit_bits *out, const uint8_t *from, const tit_forward *f);

#endif
