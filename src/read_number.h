#ifndef TIT_READ_NUMBER_H
#define TIT_READ_NUMBER_H

#include "read_tree.h"
#include "watched.h"

/*
 * Single numbers from codes that tit_quick_pack has packed, and the sums that make samples of them, for loops in which
 * each number has to wait for the one before.
 */
enum {
    TIT_NUMBER_COPY = 1 << 15, /* in the frequency of a symbol: it starts a copy */
};

/* Under sanitizers, loops with everything inside them would take long to compile. */
#if TIT_WATCHED
#define TIT_NUMBER_INLINE static inline
#else
#define TIT_NUMBER_INLINE static inline __attribute__((always_inline))
#endif

/* Differences may leave the range of their type in broken files, and then wrap around. */
TIT_NUMBER_INLINE int32_t tit_wrap_add(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

TIT_NUMBER_INLINE int32_t tit_wrap_subtract(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

TIT_NUMBER_INLINE int32_t tit_gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    const int32_t between = tit_wrap_subtract(tit_wrap_add(left, up), up_left);
    const int32_t guess = (up_left <= low) ? high : between;
    return (up_left >= high) ? low : guess;
}

/* Left or up, whichever is nearer to the gradient. */
TIT_NUMBER_INLINE int32_t tit_select_near(int32_t left, int32_t up, int32_t up_left) {
    const int64_t down = (int64_t)up - up_left;
    const int64_t across = (int64_t)left - up_left;
    return (((down < 0) ? -down : down) < ((across < 0) ? -across : across)) ? left : up;
}

/* Codes that are packed, held in a loop. */
typedef struct tit_packed_codes {
    const uint32_t *slots;
    const tit_quick_symbol *symbols;
    uint32_t slot_bits;
} tit_packed_codes;

static inline tit_packed_codes tit_packed_codes_of(const tit_coding *coding) {
    return (tit_packed_codes){
        .slots = coding->quick_slots,
        .symbols = coding->quick_symbols,
        .slot_bits = TIT_ANS_LOG_SCALE - (uint32_t)coding->codes.log_alphabet,
    };
}

/* The next number, whose code starts at first. False in front of a copy, whose token has been taken then. */
TIT_NUMBER_INLINE bool tit_take_number(const tit_packed_codes *codes, size_t first, uint32_t *state, tit_in *in,
                                       uint32_t *value) {
    const uint32_t slot_bits = codes->slot_bits;
    tit_in_fill(in);
    const uint32_t place = *state & (TIT_ANS_SCALE - 1U);
    const uint32_t number = place >> slot_bits;
    const uint32_t within = place & ((1U << slot_bits) - 1U);
    const uint32_t slot = codes->slots[first + number];
    const bool is_own = within < (slot & UINT8_MAX);
    const uint32_t symbol = is_own ? number : (slot >> 8U & UINT8_MAX);
    const uint32_t offset = within + (is_own ? 0U : slot >> 16U);
    const tit_quick_symbol *s = &codes->symbols[first + symbol];
    const uint32_t freq = s->freq;
    const uint32_t next = (freq & (TIT_NUMBER_COPY - 1U)) * (*state >> TIT_ANS_LOG_SCALE) + offset;
    /* Both ways to go on are worked out before it is known which one is right. */
    const bool is_low = next < 1U << 16U;
    const uint32_t longer = next << 16U | (uint32_t)(in->bits & UINT16_MAX);
    const uint64_t later = in->bits >> 16U;
    *state = is_low ? longer : next;
    in->bits = is_low ? later : in->bits;
    in->count -= is_low ? 16U : 0U;
    const uint32_t extra = s->extra;
    *value = s->least + (uint32_t)((in->bits & ((UINT64_C(1) << extra) - 1U)) << s->shift);
    tit_in_drop(in, extra);
    return (freq & TIT_NUMBER_COPY) == 0U;
}

TIT_NUMBER_INLINE bool tit_next_number(const tit_coding *coding, size_t first, uint32_t *state, tit_in *in,
                                       uint32_t *value) {
    const tit_packed_codes codes = tit_packed_codes_of(coding);
    return tit_take_number(&codes, first, state, in, value);
}

/* The copy whose token was taken last. */
TIT_NUMBER_INLINE void tit_start_copy(tit_symbols *symbols, uint32_t token, uint32_t *state, tit_in *in) {
    tit_in there = *in; /* so that in itself stays in registers */
    symbols->state = *state;
    tit_symbols_start_copy(symbols, token, &there);
    *state = symbols->state;
    *in = there;
}

#endif
