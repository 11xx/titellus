#ifndef TIT_ENTROPY_H
#define TIT_ENTROPY_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "prefix_code.h"

/* The entropy-coded parts of a JPEG XL codestream: least significant bit first, prefix codes of up to 15 bits. */
enum {
    TIT_MAX_CODE_BITS = TIT_PREFIX_MAX_BITS,
    TIT_ALPHABET = 1 << TIT_MAX_CODE_BITS,
    TIT_BITS_SLACK = 16,
};

/* Memory grows only in tit_bits_reserve and tit_tail_reserve; the put functions rely on it. */
typedef struct tit_bits {
    uint8_t *data;
    size_t len;
    size_t capacity;
    uint64_t bits;
    uint32_t count;
} tit_bits;

/* How a value becomes a token and raw bits: values below 1 << split are tokens of their own. */
typedef struct tit_uint_config {
    uint8_t split;
    uint8_t msb;
    uint8_t lsb;
} tit_uint_config;

typedef struct tit_token {
    uint32_t token;
    uint32_t extra;
    uint32_t extra_bits;
} tit_token;

/* Working memory for building one code. */
enum {
    TIT_CODE_WORDS = 3, /* of it for each symbol */
};
typedef struct tit_code_scratch {
    uint64_t room[TIT_CODE_WORDS * TIT_ALPHABET];
} tit_code_scratch;

/* Enough of it for codes of so many symbols. Null when memory runs out. */
tit_code_scratch *tit_new_code_scratch(uint32_t symbols);

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "words are compared and packed as little endian");

/* Makes room for this many more bytes of output; false when memory runs out, which leaves the output as it was. */
bool tit_bits_reserve(tit_bits *w, size_t bytes);

/* Moves whole bytes out. At most 7 bits stay behind, so up to 56 may be added before the next flush. */
static inline void tit_flush(tit_bits *w) {
    memcpy(w->data + w->len, &w->bits, sizeof w->bits);
    w->len += w->count >> 3U;
    w->bits >>= w->count & ~7U;
    w->count &= 7U;
}

static inline void tit_add(tit_bits *w, uint64_t value, uint32_t count) {
    w->bits |= value << w->count;
    w->count += count;
}

static inline void tit_put(tit_bits *w, uint64_t value, uint32_t count) {
    tit_add(w, value, count);
    tit_flush(w);
}

void tit_align(tit_bits *w);

/* Appends bytes, for which there is room. They may lie further back in the memory of the output, 16 bytes or more. */
void tit_put_bytes(tit_bits *w, const uint8_t *from, size_t bytes);

/* Appends all bits of another output, those that make no whole byte too. */
bool tit_put_bits(tit_bits *w, const tit_bits *more);

/* The format's four-way integer field: a selector of two bits, then the value less an offset in a chosen width. */
typedef struct tit_u32 {
    uint32_t offset[4];
    uint8_t bits[4];
} tit_u32;

void tit_put_u32(tit_bits *w, const tit_u32 *field, uint32_t value);

static inline uint32_t tit_pack_signed(int32_t v) {
    return ((uint32_t)v << 1U) ^ (uint32_t)(v >> 31);
}

static inline tit_token tit_tokenize(tit_uint_config c, uint32_t value) {
    if (value >> c.split == 0U) {
        return (tit_token){.token = value};
    }
    uint32_t n = 31U - (uint32_t)__builtin_clz(value);
    uint32_t extra_bits = n - c.msb - c.lsb;
    uint32_t top = (value >> (n - c.msb)) & ((1U << c.msb) - 1U);
    return (tit_token){
        .token = (1U << c.split) + ((n - c.split) << (c.msb + c.lsb)) + (top << c.lsb) + (value & ((1U << c.lsb) - 1U)),
        .extra = (value >> c.lsb) & ((1U << extra_bits) - 1U),
        .extra_bits = extra_bits,
    };
}

/*
 * Lengths and bits of a short code of at most 15 bits, the shortest there is where that limit does not matter. A lone
 * used symbol gets a code of no bits.
 */
void tit_build_code(const uint32_t *freq, uint32_t symbols, tit_prefix_code *codes, tit_code_scratch *scratch);

/* The same with another limit, which must leave room for all symbols that are used. */
void tit_build_short_code(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, tit_prefix_code *codes,
                          tit_code_scratch *scratch);

/* The number of symbols a code must announce: one more than the last used one, and at least one. */
uint32_t tit_alphabet_size(const uint32_t *freq, uint32_t symbols);

/* Each writer below reserves its own room and returns false when memory runs out. */
bool tit_put_uint_config(tit_bits *w, tit_uint_config c, uint32_t log_alphabet);
bool tit_put_alphabet_size(tit_bits *w, uint32_t size);
bool tit_put_code(tit_bits *w, const uint32_t *freq, const tit_prefix_code *codes, uint32_t alphabet,
                  tit_code_scratch *scratch);

#endif
