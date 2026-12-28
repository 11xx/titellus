#include "forward.h"

/* Moves words by some bits, after which those of last come first. */
static void move_words(uint8_t *restrict to, const uint8_t *restrict from, size_t words, uint64_t last, uint32_t bits) {
    for (size_t i = 0; i < words; ++i) {
        uint64_t word;
        memcpy(&word, from + i * sizeof word, sizeof word);
        const uint64_t moved = last >> (63U - bits) >> 1U | word << bits;
        memcpy(to + i * sizeof word, &moved, sizeof moved);
        last = word;
    }
}

void tit_forward_append(tit_bits *out, const uint8_t *from, const tit_forward *f) {
    const size_t bytes = (size_t)(f->at - from);
    const size_t words = bytes / sizeof(uint64_t);
    if (words > 0U) {
        uint64_t last;
        memcpy(&last, from + (words - 1U) * sizeof last, sizeof last);
        move_words(out->data + out->len, from, words, out->bits << (63U - out->count) << 1U, out->count);
        out->len += words * sizeof last;
        out->bits = last >> (63U - out->count) >> 1U;
    }
    for (size_t i = words * sizeof(uint64_t); i < bytes; ++i) {
        tit_put(out, from[i], 8U);
    }
    tit_put(out, f->bits, (uint32_t)f->count);
}
