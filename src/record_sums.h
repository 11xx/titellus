#ifndef TIT_RECORD_SUMS_H
#define TIT_RECORD_SUMS_H

#include <stdbool.h>
#include <stdint.h>

#include "entropy.h"
#include "record_frame.h"
#include "titellus.h"

/*
 * Frames that are added to the one before. Films and fades change all their pixels, but few of them by much. What is
 * coded is a picture of the differences, in the middle of whose range no difference stands, so that the writer of still
 * pictures can take it. A flat sheet below zero, which a patch adds to all of it, brings the middle back to zero.
 */
enum {
    TIT_SUM_MIDDLE = 128,
};

typedef enum tit_sum_kind {
    TIT_SUM_WORSE = 0, /* or hardly better */
    TIT_SUM_DRAWN, /* most pixels change alike, as in a fade */
    TIT_SUM_FILMED, /* the differences are without order, and best written like a photograph */
} tit_sum_kind;

/* Finds out by a sample of its rows whether a box of a picture is better written as such a sum. */
tit_sum_kind tit_judge_sum(const uint32_t *now, const uint32_t *before, uint32_t width, titellus_rectangle box);

/*
 * Fills a box of to with the differences. A sample holds only half of the largest ones: what is left of them is for
 * another round, which gets the number of those before it. False when there has to be one. All pictures have rows of
 * width pixels of four bytes, whose last one is always 255.
 */
bool tit_take_differences(const uint32_t *now, const uint32_t *before, uint32_t width, titellus_rectangle box,
                          uint32_t round, uint32_t *to);

/* Appends the flat sheet. */
bool tit_put_middle_sheet(tit_bits *out, uint32_t width, uint32_t height, uint32_t slot);

/* Appends a frame for no time that shows what one slot has, so that another one keeps it too. */
bool tit_put_shown_again(tit_bits *out, uint32_t width, uint32_t height, uint32_t from, uint32_t to);

#endif
