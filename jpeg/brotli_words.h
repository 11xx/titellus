#ifndef TIJ_BROTLI_WORDS_H
#define TIJ_BROTLI_WORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The words that every reader of Brotli knows, from the appendices A and B of RFC 7932. */
enum {
    TIJ_SHORTEST_WORD = 4,
    TIJ_LONGEST_WORD = 24,
    TIJ_WORD_FORMS = 121,
    TIJ_WORD_ROOM = 38, /* for any form of any word */
};

/*
 * Writes the form of a word that this number stands for and gives its length, which may be 0. False when there is no
 * such word.
 */
bool tij_brotli_word(uint32_t length, uint32_t number, uint8_t out[TIJ_WORD_ROOM], uint32_t *size);

#endif
