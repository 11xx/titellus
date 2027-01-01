#ifndef TIT_COPIES_H
#define TIT_COPIES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Stretches of numbers that came before in the same stream, where a copy takes fewer bits than the numbers. */
enum {
    TIT_COST_BIT = 16, /* the unit of costs is this part of a bit */
};

typedef struct tit_copy {
    uint32_t at;
    uint32_t length;
    uint32_t distance;
} tit_copy;

/* From first to last, without overlaps. */
typedef struct tit_copies {
    tit_copy *items;
    size_t capacity;
    size_t count;
} tit_copies;

/*
 * Adds the copies among count numbers to a list. spent holds, for each of them and for the end, what all numbers before
 * it cost when none are copied. A wide search keeps more places and tries cheaper runs. False when memory runs out.
 */
bool tit_find_copies(tit_copies *copies, const uint32_t *numbers, const uint32_t *spent, uint32_t count, bool wide);

/* The number by which the format tells a distance: short steps have codes of their own unless width is 0. */
uint32_t tit_distance_code(uint32_t distance, uint32_t width);

#endif
