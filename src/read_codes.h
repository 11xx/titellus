#ifndef TIT_READ_CODES_H
#define TIT_READ_CODES_H

#include "ans.h"
#include "read_bits.h"
#include "read_guard.h"

/*
 * The entropy codes in front of a coded stream, and the numbers that come out of it. Each number is read in a context;
 * contexts share a smaller number of codes. A stream may also repeat what it has already given.
 */
enum {
    TIT_CODES_MAX = 256,
    TIT_ROOT_BITS = 10, /* what the first look into the table of a prefix code covers at most */
    TIT_COPY_WINDOW = 1 << 20,
    TIT_NEAR_DISTANCES = 120,
    TIT_WINDOW_BLOCK = 1024,
};

/* A part of the states of an ANS code. It belongs to the symbol with the same number up to own, then to another one. */
typedef struct tit_ans_slot {
    uint8_t own;
    uint8_t other;
    uint16_t own_freq;
    uint16_t other_freq;
    uint16_t other_first; /* added to the place in the slot */
} tit_ans_slot;

/* An answer of the table of a prefix code, or the way to a second table for codes longer than the root. */
typedef struct tit_prefix_entry {
    uint16_t symbol; /* or where the second table starts, from the first one on */
    uint8_t len;
    uint8_t second_bits; /* 0 for an answer */
} tit_prefix_entry;

typedef struct tit_codes {
    uint8_t *map; /* the code of each context, and one more for distances when there are copies */
    uint32_t contexts;
    uint32_t count;
    bool prefix;
    bool copies;
    uint8_t log_alphabet; /* of ANS codes */
    uint8_t distance_code;
    tit_uint_config length_config;
    uint32_t first_length; /* tokens from here on are lengths of copies */
    uint32_t min_length;
    tit_ans_slot *slots; /* 1 << log_alphabet for each code */
    tit_prefix_entry *entries;
    uint32_t first_entry[TIT_CODES_MAX];
    uint8_t root_bits[TIT_CODES_MAX];
    int32_t lone[TIT_CODES_MAX]; /* the only symbol of a code that costs no bits, or -1 */
    tit_uint_config configs[TIT_CODES_MAX];
} tit_codes;

typedef struct tit_symbols {
    const tit_codes *codes;
    uint32_t state;
    uint32_t *window; /* the last numbers, when there are copies; one after the other unless the stream is sparse */
    uint32_t *places; /* where each block of them lies in the window, plus one, or 0 for zeros never put down */
    uint32_t blocks; /* of the window that are in use */
    uint32_t room; /* for so many */
    tit_guard *guard;
    uint32_t mask;
    uint32_t given;
    uint32_t copy_from;
    uint32_t copy_left;
    uint32_t width; /* near distances are given as rows and columns of this width; 0 has none */
} tit_symbols;

/* Leaves codes empty when it fails. */
titellus_status tit_codes_read(tit_guard *guard, tit_in *in, uint32_t contexts, tit_codes *codes);
void tit_codes_close(tit_guard *guard, tit_codes *codes);

/* Starts a stream of at most this many numbers, of which most are zero if it is sparse. The codes have to stay. */
titellus_status tit_symbols_open(tit_guard *guard, const tit_codes *codes, tit_in *in, uint32_t width, uint64_t most,
                                 bool sparse, tit_symbols *symbols);
void tit_symbols_close(tit_guard *guard, tit_symbols *symbols);

/* Whether the stream ended as a sound one does. */
static inline bool tit_symbols_ended(const tit_symbols *s) {
    return s->codes->prefix || s->state == TIT_ANS_INITIAL;
}

/* How far back a copy reaches, from what the file says about it. */
uint32_t tit_copy_distance(uint32_t value, uint32_t width);

/* Needs 15 bits. */
static inline uint32_t tit_prefix_token(const tit_codes *c, uint32_t code, tit_in *in) {
    const tit_prefix_entry *table = c->entries + c->first_entry[code];
    tit_prefix_entry e = table[tit_in_peek(in, c->root_bits[code])];
    if (__builtin_expect(e.second_bits != 0U, 0)) {
        tit_in_drop(in, c->root_bits[code]);
        e = table[e.symbol + tit_in_peek(in, e.second_bits)];
    }
    tit_in_drop(in, e.len);
    return e.symbol;
}

/* Needs 16 bits. */
static inline uint32_t tit_ans_token(const tit_codes *c, uint32_t code, uint32_t *state, tit_in *in) {
    const uint32_t place = *state & (TIT_ANS_SCALE - 1U);
    const uint32_t slot_bits = TIT_ANS_LOG_SCALE - (uint32_t)c->log_alphabet;
    const uint32_t number = place >> slot_bits;
    const uint32_t within = place & ((1U << slot_bits) - 1U);
    const tit_ans_slot slot = c->slots[(code << c->log_alphabet) + number];
    const bool own = within < slot.own;
    const uint32_t freq = own ? slot.own_freq : slot.other_freq;
    const uint32_t offset = own ? within : slot.other_first + within;
    uint32_t next = freq * (*state >> TIT_ANS_LOG_SCALE) + offset;
    if (next < 1U << 16U) {
        next = next << 16U | tit_in_take(in, 16U);
    }
    *state = next;
    return own ? number : slot.other;
}

static inline uint32_t tit_symbols_token(tit_symbols *s, uint32_t code, tit_in *in) {
    return s->codes->prefix ? tit_prefix_token(s->codes, code, in) : tit_ans_token(s->codes, code, &s->state, in);
}

/* The place of the highest bit of the number behind a token that is not a number itself. The format allows 31. */
static inline uint32_t tit_token_order(tit_uint_config c, uint32_t token) {
    return c.split + ((token - (1U << c.split)) >> (c.msb + c.lsb));
}

/* The number behind a token. Needs 31 bits. One of more than 32 bits spoils the reading. */
static inline uint32_t tit_token_value(tit_uint_config c, uint32_t token, tit_in *in) {
    const uint32_t split = 1U << c.split;
    if (token < split) {
        return token;
    }
    const uint32_t order = tit_token_order(c, token);
    if (__builtin_expect(order > 31U, 0)) {
        tit_in_spoil(in);
        return 0U;
    }
    const uint32_t extra = order - c.msb - c.lsb;
    const uint32_t top = 1U << c.msb | ((token >> c.lsb) & ((1U << c.msb) - 1U));
    return (top << extra | tit_in_take(in, extra)) << c.lsb | (token & ((1U << c.lsb) - 1U));
}

/* Reads a copy whose length has begun with this token, up to but without its first number. */
void tit_symbols_start_copy(tit_symbols *s, uint32_t token, tit_in *in);

/* A number of the last ones, whose block has a place. */
static inline uint32_t *tit_symbols_at(const tit_symbols *s, uint32_t at) {
    return s->window + (size_t)(s->places[at / TIT_WINDOW_BLOCK] - 1U) * TIT_WINDOW_BLOCK + at % TIT_WINDOW_BLOCK;
}

/* Finds room for a block, and puts down the zeros that come before its first other number. The guard notes a failure. */
void tit_symbols_begin_block(tit_symbols *s, uint32_t at);

/* Keeps a number for copies, if there may be any. */
static inline void tit_symbols_put(tit_symbols *s, uint32_t value) {
    if (s->window == NULL) {
        return;
    }
    const uint32_t at = s->given++ & s->mask;
    if (__builtin_expect(s->places[at / TIT_WINDOW_BLOCK] == 0U, 0)) {
        if (value == 0U) {
            return;
        }
        tit_symbols_begin_block(s, at);
    }
    *tit_symbols_at(s, at) = value;
}

static inline uint32_t tit_symbols_copy(tit_symbols *s) {
    const uint32_t at = s->copy_from++ & s->mask;
    const uint32_t value = (s->places[at / TIT_WINDOW_BLOCK] != 0U) ? *tit_symbols_at(s, at) : 0U;
    s->copy_left -= 1U;
    tit_symbols_put(s, value);
    return value;
}

/* How many of the next numbers, up to most, are copies that are zero. */
uint32_t tit_symbols_zeros(const tit_symbols *s, uint32_t most);

/* Goes on behind copied numbers that are known to be zero. */
void tit_symbols_skip_zeros(tit_symbols *s, uint32_t count);

/* The next number, for a code. copies tells whether the stream may have them, so that loops can be made for each. */
static inline uint32_t tit_symbols_next(tit_symbols *s, uint32_t code, tit_in *in, bool copies) {
    if (copies && s->copy_left > 0U) {
        return tit_symbols_copy(s);
    }
    tit_in_fill(in);
    const uint32_t token = tit_symbols_token(s, code, in);
    if (!copies) {
        return tit_token_value(s->codes->configs[code], token, in);
    }
    if (token >= s->codes->first_length) {
        tit_symbols_start_copy(s, token, in);
        return tit_symbols_copy(s);
    }
    const uint32_t value = tit_token_value(s->codes->configs[code], token, in);
    tit_symbols_put(s, value);
    return value;
}

/* The next number, for a context. */
static inline uint32_t tit_symbols_read(tit_symbols *s, uint32_t context, tit_in *in) {
    return tit_symbols_next(s, s->codes->map[context], in, s->codes->copies);
}

#endif
