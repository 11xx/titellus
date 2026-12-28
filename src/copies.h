#ifndef TIT_COPIES_H
#define TIT_COPIES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Stretches of numbers that came before in the same stream, where a copy takes fewer bits than the numbers. */
enum {
    TIT_COST_BIT = 16, /* the unit of costs is this part of a bit */
    TIT_COPY_HASH_BITS = 13,
};

typedef struct tit_copy {
    uint32_t at;
    uint32_t length;
    uint32_t distance;
} tit_copy;

/* Memory for one search at a time. */
typedef struct tit_copy_finder {
    uint32_t heads[1 << TIT_COPY_HASH_BITS];
    uint32_t *chain; /* one for each number */
    size_t chain_capacity;
    tit_copy *copies; /* the result, from first to last, without overlaps */
    size_t capacity;
    size_t count;
} tit_copy_finder;

/*
 * Finds copies among count numbers. spent holds, for each of them and for the end, what all numbers before it cost
 * when none are copied. False when memory runs out.
 */
bool tit_find_copies(tit_copy_finder *f, const uint32_t *numbers, const uint32_t *spent, uint32_t count);

/* The number by which the format tells a distance: small steps up and left have short ones of their own. */
uint32_t tit_distance_code(uint32_t distance, uint32_t width);

#endif
