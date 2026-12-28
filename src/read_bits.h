#ifndef TIT_READ_BITS_H
#define TIT_READ_BITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "entropy.h"
#include "titellus.h"

/*
 * Takes bits from memory, the lowest one first. Behind the end stand zeros without number, so nothing has to be checked
 * while reading; tit_in_failed tells afterwards whether any of them were used, or something else was wrong.
 */
enum {
    TIT_SPOILED = 1 << 30, /* more zeros than any reading past the end makes */
};

typedef struct tit_in {
    const uint8_t *at;
    const uint8_t *end;
    uint64_t bits; /* what stands above count is right, or zero */
    uint32_t count;
    uint32_t zeros; /* of count, bits that no byte stands for */
} tit_in;

static inline tit_in tit_in_open(const uint8_t *data, size_t size) {
    return (tit_in){.at = data, .end = data + size};
}

static inline void tit_in_fill_slowly(tit_in *in) {
    while (in->count <= 56U) {
        if (in->at < in->end) {
            in->bits |= (uint64_t)*in->at << in->count;
            in->at += 1U;
        } else {
            in->zeros += 8U;
        }
        in->count += 8U;
    }
}

/* Afterwards at least 56 bits are there. */
static inline void tit_in_fill(tit_in *in) {
    if (__builtin_expect(in->end - in->at >= 8, 1)) {
        uint64_t word;
        memcpy(&word, in->at, sizeof word);
        in->bits |= word << in->count;
        in->at += (63U - in->count) >> 3U;
        in->count |= 56U;
        return;
    }
    tit_in_fill_slowly(in);
}

static inline uint32_t tit_in_peek(const tit_in *in, uint32_t count) {
    return (uint32_t)(in->bits & ((UINT64_C(1) << count) - 1U));
}

static inline void tit_in_drop(tit_in *in, uint32_t count) {
    in->bits >>= count;
    in->count -= count;
}

/* Up to 32 bits that are known to be there. */
static inline uint32_t tit_in_take(tit_in *in, uint32_t count) {
    const uint32_t value = tit_in_peek(in, count);
    tit_in_drop(in, count);
    return value;
}

static inline uint32_t tit_in_read(tit_in *in, uint32_t count) {
    tit_in_fill(in);
    return tit_in_take(in, count);
}

static inline bool tit_in_flag(tit_in *in) {
    return tit_in_read(in, 1U) != 0U;
}

static inline bool tit_in_failed(const tit_in *in) {
    return in->zeros > in->count;
}

/* Notes that what was read is not allowed, unless it came from behind the end. */
static inline void tit_in_spoil(tit_in *in) {
    in->zeros = tit_in_failed(in) ? in->zeros : TIT_SPOILED;
}

static inline void tit_in_spoil_unless(tit_in *in, bool allowed) {
    if (!allowed) {
        tit_in_spoil(in);
    }
}

/* What to say about a reading that failed. */
static inline titellus_status tit_in_fault(const tit_in *in) {
    return (in->zeros >= (uint32_t)TIT_SPOILED) ? TITELLUS_DAMAGED : TITELLUS_CUT_OFF;
}

/* Goes to the start of the next byte; false when the bits skipped are not zero. */
static inline bool tit_in_align(tit_in *in) {
    return tit_in_take(in, in->count & 7U) == 0U;
}

/* The next byte that is not read yet, once aligned; the end when more was read than there is. */
static inline const uint8_t *tit_in_place(const tit_in *in) {
    return tit_in_failed(in) ? in->end : in->at - (in->count - in->zeros) / 8U;
}

/* Goes on behind this many bits. */
void tit_in_skip(tit_in *in, uint64_t count);

/* The same for numbers with a fraction in 16 bits, which have to be finite. */
void tit_in_skip_halves(tit_in *in, uint32_t count);

/* The format's integer field with a choice of four widths, and its field for numbers of up to 64 bits. */
uint32_t tit_in_read_u32(tit_in *in, const tit_u32 *field);
uint64_t tit_in_read_u64(tit_in *in);

static inline int32_t tit_unpack_signed(uint32_t v) {
    return (int32_t)((v >> 1U) ^ (0U - (v & 1U)));
}

#endif
