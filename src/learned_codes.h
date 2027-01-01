#ifndef TIT_LEARNED_CODES_H
#define TIT_LEARNED_CODES_H

#include "learned_tree.h"
#include "symbols.h"

/* The codes of the numbers that a learned tree leaves. Each code makes tokens in the way that takes the fewest bits. */
enum {
    TIT_EXACT_KINDS = 256, /* the numbers that are a kind of their own */
    TIT_NUMBER_KINDS = TIT_EXACT_KINDS + 16 * 8, /* of numbers that every way to make tokens treats alike */
    TIT_TOKEN_WAYS = 8,
};

typedef uint32_t tit_kind_counts[TIT_NUMBER_KINDS];

typedef struct tit_learned_codes {
    uint8_t code_of[TIT_ALL_LEAVES]; /* of each leaf */
    tit_codes codes; /* each of which is a context of its own */
    tit_uint_config configs[TIT_MAX_CONTEXTS]; /* of each code */
    tit_counts counts; /* of tokens in each code */
    uint8_t ways[TIT_MAX_CONTEXTS]; /* to make tokens: the number of each code's config */
    tit_symbol symbols[TIT_TOKEN_WAYS][TIT_EXACT_KINDS]; /* in the first code, for each way and number */
} tit_learned_codes;

/* Larger numbers are told apart by their length, the two bits behind the first and the last two. */
static inline uint32_t tit_number_kind(uint32_t number) {
    if (number < TIT_EXACT_KINDS) {
        return number;
    }
    const uint32_t length = 31U - (uint32_t)__builtin_clz(number);
    return TIT_EXACT_KINDS + ((length - 8U) << 4U | (number >> (length - 2U) & 3U) << 2U | (number & 3U));
}

/* Makes codes for the numbers of all leaves, which were counted. False when memory runs out; free them all the same. */
bool tit_learned_make_codes(tit_learned_codes *codes, tit_kind_counts *counts, uint32_t leaves);
void tit_learned_free_codes(tit_learned_codes *codes);

/* Appends the tree with its codes, and what a reader needs to know of these. The pool's run may be its last. */
bool tit_learned_put_front(tit_bits *out, tit_pool *pool, tit_learned_tree *tree, uint32_t parts,
                           tit_learned_codes *codes);

/* What is written of numbers of a part, whose leaves are numbered from its first one on. */
void tit_learned_list_symbols(const tit_learned_codes *codes, uint32_t first_leaf, const uint8_t *leaves,
                              const uint16_t *numbers, size_t count, tit_symbol *symbols);

#endif
