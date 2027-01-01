#ifndef TIT_NUMBERS_H
#define TIT_NUMBERS_H

#include "copies.h"
#include "neighbours.h"
#include "symbols.h"

/*
 * Turns rows of places in a palette into the numbers that stand for them. How a pixel is written follows from its
 * neighbours: that is its way, a context and the place that its number counts from.
 */
enum {
    TIT_FROM_START, /* the place where the palette of the pixel's class begins */
    TIT_FROM_LEFT,
    TIT_FROM_UP,
    TIT_WAY_BITS = 2, /* below the context */
    TIT_MOST_IN_ROW = 256,
};

/* What each token costs, in the unit of copies.h, in one context. */
typedef uint16_t tit_token_costs[TIT_FIRST_LENGTH];

static inline uint16_t tit_way(uint32_t context, uint32_t from) {
    return (uint16_t)(context << TIT_WAY_BITS | from);
}

/* The way for a predictor, which is zero, left or up. */
static inline uint16_t tit_way_of(uint32_t context, tit_predictor predictor) {
    return tit_way(context, (predictor == TIT_PREDICT_ZERO)   ? TIT_FROM_START
                            : (predictor == TIT_PREDICT_LEFT) ? TIT_FROM_LEFT
                                                              : TIT_FROM_UP);
}

/* Writes the numbers of a row of at most TIT_MOST_IN_ROW pixels, and the symbols for them, which are not counted. */
void tit_number_row(const tit_pixel_row *row, const uint16_t *ways, uint32_t start, uint32_t *numbers,
                    tit_symbol *symbols);

/* The symbols of at most TIT_MOST_IN_ROW numbers, in the contexts of their ways. They are not counted. */
void tit_make_symbols(const uint16_t *numbers, const uint16_t *ways, uint32_t count, tit_symbol *symbols);

/* Counts symbols, which is fastest where many are alike. */
void tit_count_symbols(tit_counts *counts, const tit_symbol *symbols, uint32_t count);

enum { TIT_GUESSES = 3 }; /* of what a pixel counts from: the start, the pixel to the left, the one above */

/* The tokens that the pixels of a row would have with each of the guesses for all of them. */
void tit_guess_tokens(const tit_pixel_row *row, uint32_t start, uint8_t tokens[TIT_GUESSES][TIT_MOST_IN_ROW]);

/* Notes what all symbols before each one cost, from sum on, and returns the new sum. The first costs are of context. */
uint32_t tit_sum_costs(const tit_symbol *symbols, uint32_t count, const tit_token_costs *costs, uint32_t context,
                       uint32_t sum, uint32_t *spent);

/*
 * Counts the symbols of count pixels, which stand behind those that a stream has, and puts copies in the place of those
 * that they stand for. distances is the context of the copies' distances, and width that of the stream's widest
 * channel. If copied is not null it notes the contexts of all pixels inside of copies.
 */
void tit_keep_symbols(tit_symbols *s, uint32_t count, const tit_copies *copies, uint32_t distances, uint32_t width,
                      bool copied[TIT_MAX_CONTEXTS]);

#endif
