#ifndef TIT_SYMBOLS_H
#define TIT_SYMBOLS_H

#include "ans.h"
#include "pool.h"
#include "tree.h"

/*
 * Streams of numbers that share a set of codes. Each number is written in a context, and contexts whose numbers are
 * spread alike share a code. A stream can also say that numbers repeat, as a run of the last one or a copy.
 */
enum {
    TIT_MAX_CONTEXTS = 256,
    TIT_MOST_SHARING = 1024, /* contexts that are shared out among as many codes as there can be contexts */
    TIT_FIRST_LENGTH = 96, /* the token of the shortest copy here, above those of all numbers in streams with copies */
    TIT_TOKENS = 176, /* which leaves room for a copy of all pixels of the largest group */
    TIT_MIN_COPY = 3,
    TIT_STREAMS_AT_ONCE = 4,
    TIT_COPY_LAST = 1, /* the distance code of the number before, whatever the width */
};

/* The tag holds the number of extra bits, the token and the context, each in a byte, from the lowest up. */
typedef struct tit_symbol {
    uint32_t extra;
    uint32_t tag;
} tit_symbol;

enum { TIT_TOKEN_SHIFT = 8, TIT_CONTEXT_SHIFT = 16 };

static inline uint32_t tit_symbol_bits(tit_symbol s) {
    return s.tag & 0xFFU;
}

static inline uint32_t tit_symbol_token(tit_symbol s) {
    return s.tag >> TIT_TOKEN_SHIFT & 0xFFU;
}

static inline uint32_t tit_symbol_context(tit_symbol s) {
    return s.tag >> TIT_CONTEXT_SHIFT;
}

typedef struct tit_counts {
    uint32_t of[TIT_MAX_CONTEXTS][TIT_TOKENS];
} tit_counts;

static inline void tit_count_symbol(tit_counts *counts, tit_symbol s) {
    counts->of[tit_symbol_context(s)][tit_symbol_token(s)] += 1U;
}

/* The symbols of one stream in their order. Memory grows only in tit_symbols_reserve. */
typedef struct tit_symbols {
    tit_symbol *items;
    size_t capacity;
    size_t count;
    tit_counts *counts; /* lent; what is pushed is counted here */
} tit_symbols;

typedef struct tit_codes {
    uint8_t map[TIT_MAX_CONTEXTS]; /* the code of each context */
    uint32_t count;
    tit_ans_code *codes;
} tit_codes;

static const tit_uint_config tit_length_config = {.split = 4, .msb = 2, .lsb = 0};
static const tit_uint_config tit_distance_config = {.split = 4, .msb = 2, .lsb = 0};

bool tit_symbols_reserve(tit_symbols *s, size_t more);

static inline void tit_push_token(tit_symbols *s, uint32_t context, tit_token t) {
    const uint32_t tag = t.extra_bits | t.token << TIT_TOKEN_SHIFT | context << TIT_CONTEXT_SHIFT;
    const tit_symbol symbol = {.extra = t.extra, .tag = tag};
    tit_count_symbol(s->counts, symbol);
    s->items[s->count++] = symbol;
}

static inline void tit_push(tit_symbols *s, uint32_t context, tit_uint_config config, uint32_t value) {
    const tit_token t = tit_tokenize(config, value);
    tit_push_token(s, context, t);
}

/* Repeats length numbers from further back. Two symbols, the second in a context of its own. */
static inline void tit_push_copy(tit_symbols *s, uint32_t context, uint32_t distances, uint32_t length,
                                 uint32_t distance_code) {
    tit_token t = tit_tokenize(tit_length_config, length - TIT_MIN_COPY);
    t.token += TIT_FIRST_LENGTH;
    tit_push_token(s, context, t);
    tit_push(s, distances, tit_distance_config, distance_code);
}

void tit_add_counts(tit_counts *sum, const tit_counts *more, uint32_t contexts);

/* The bits that the counts of this many tokens take with a code of their own, and those of the code's description. */
float tit_counts_cost(const uint32_t *counts, uint32_t tokens);

/*
 * Shares out contexts, whose tokens were counted, among as few codes as pay, and not more than most. map gets the code
 * of each. False when memory runs out.
 */
bool tit_share_codes(const uint32_t (*counts)[TIT_TOKENS], uint32_t contexts, uint32_t most, uint8_t *map,
                     uint32_t *codes);

/*
 * Shares out the contexts among codes. The last one is for the distances of copies if there are any, and keeps a code
 * of its own. False when memory runs out.
 */
bool tit_group_contexts(tit_codes *codes, const tit_counts *counts, uint32_t contexts, bool has_copies);

/* How a stream's front describes its numbers. */
typedef struct tit_stream_kind {
    const uint8_t *map; /* the code for each context as the format counts them, copies' distances last */
    uint32_t contexts;
    bool has_copies;
    tit_uint_config config; /* of all contexts but the distances, */
    const tit_uint_config *configs; /* or one for each code, where this is not null */
} tit_stream_kind;

/* Appends what a reader needs before the first stream, and prepares the codes. */
bool tit_put_codes(tit_bits *out, tit_pool *pool, tit_codes *codes, const tit_counts *counts, uint32_t contexts,
                   const tit_stream_kind *kind, tit_code_scratch *scratch);

/* Appends one stream. */
bool tit_put_symbols(tit_bits *out, const tit_codes *codes, const tit_symbols *symbols);

/* Appends some streams to outputs of their own, which takes much less time than one by one. */
bool tit_put_streams(tit_bits *const *out, const tit_codes *codes, const tit_symbols *const *symbols, uint32_t count);

/* The same on all threads. */
bool tit_put_all_streams(tit_pool *pool, tit_bits *const *out, const tit_codes *codes,
                         const tit_symbols *const *symbols, uint32_t count);
void tit_free_codes(tit_codes *codes);

#endif
