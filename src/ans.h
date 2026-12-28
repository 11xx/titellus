#ifndef TIT_ANS_H
#define TIT_ANS_H

#include "entropy.h"

/* JPEG XL's other entropy code: a symbol costs a fraction of a bit when it is likely, and is written last to first. */
enum {
    TIT_ANS_LOG_SCALE = 12,
    TIT_ANS_SCALE = 1 << TIT_ANS_LOG_SCALE, /* the frequencies of a code add up to this */
    TIT_ANS_ALPHABET = 256,
    TIT_ANS_INITIAL = 0x130000,
};

typedef struct tit_ans_symbol {
    uint64_t reciprocal; /* rounds up, for an exact division of any state */
    uint32_t freq;
    uint32_t first; /* where its places start in the code's list */
} tit_ans_symbol;

typedef struct tit_ans_code {
    tit_ans_symbol symbols[TIT_ANS_ALPHABET];
    uint16_t places[TIT_ANS_SCALE]; /* for each symbol, the states it can come from */
} tit_ans_code;

/*
 * Writes from the end of a stream's memory towards what the stream already holds. Raw bits may be put in the same way,
 * so prefix codes can share the loops that have to run backwards for this code.
 */
typedef struct tit_tail {
    tit_bits *out;
    uint8_t *at;
    uint64_t bits;
    uint32_t count; /* below 8 after a flush, and at most 63 before it */
    uint32_t state;
} tit_tail;

/* Scales counts of up to 1 << log_alphabet symbols, prepares their code and appends its description. */
bool tit_put_ans_code(tit_bits *w, const uint32_t *counts, uint32_t log_alphabet, tit_ans_code *code);

/* Starts behind out, with room for about this many bytes. Until it is finished, out must be left alone. */
bool tit_tail_start(tit_tail *t, tit_bits *out, size_t bytes);

/* Makes room for this many more symbols; false when memory runs out. */
bool tit_tail_reserve(tit_tail *t, size_t symbols);

/* Puts raw bits before everything written so far. */
static inline void tit_tail_add(tit_tail *t, uint64_t value, uint32_t count) {
    t->bits = t->bits << count | value;
    t->count += count;
}

static inline void tit_tail_flush(tit_tail *t) {
    const uint64_t word = t->bits << (63U - t->count) << 1U;
    memcpy(t->at - sizeof word, &word, sizeof word);
    t->at -= t->count >> 3U;
    t->count &= 7U;
}

/* Puts a symbol and the raw bits that follow it, 16 bits more than those at most. */
static inline void tit_tail_add_symbol(tit_tail *t, const tit_ans_code *code, uint32_t symbol, uint32_t extra,
                                       uint32_t extra_bits) {
    const tit_ans_symbol *s = &code->symbols[symbol];
    const uint32_t is_full = (uint32_t)(t->state >> (32 - TIT_ANS_LOG_SCALE) >= s->freq);
    const uint32_t shift = is_full << 4U; /* no branch, because nobody could foresee it */
    tit_tail_add(t, (uint64_t)extra << shift | (t->state & (0U - is_full) & 0xFFFFU), extra_bits + shift);
    const uint32_t state = t->state >> shift;
    const uint32_t turns = (uint32_t)((state * s->reciprocal) >> (32 + TIT_ANS_LOG_SCALE));
    t->state = (turns << TIT_ANS_LOG_SCALE) + code->places[s->first + state - turns * s->freq];
}

/* Puts the state that a reader of this code begins with. */
void tit_tail_add_state(tit_tail *t);

/* Closes the gap between the stream and what was written. */
void tit_tail_finish(tit_tail *t);

#endif
