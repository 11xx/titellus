#ifndef TIT_COLOURS_H
#define TIT_COLOURS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A set of 32-bit values that numbers them as they come and counts how often each does. */
typedef struct tit_colours {
    uint64_t *slots; /* a value, and in the lower half one more than its number; 0 when free */
    uint32_t bits;
    uint32_t *values;
    uint32_t *uses;
    uint32_t count;
} tit_colours;

bool tit_colours_open(tit_colours *c);
void tit_colours_close(tit_colours *c);

static inline uint32_t tit_colours_slot(const tit_colours *c, uint32_t value) {
    return (value * 0x9E3779B1U ^ value >> 15U) * 0x85EBCA77U >> (32U - c->bits);
}

/* What tit_colours_add does when a value is not where it is looked for first. */
uint32_t tit_colours_search(tit_colours *c, uint32_t value, uint32_t uses);

/* The number of a value, which is counted as used this many times more. UINT32_MAX when memory runs out. */
static inline uint32_t tit_colours_add(tit_colours *c, uint32_t value, uint32_t uses) {
    const uint64_t slot = c->slots[tit_colours_slot(c, value)];
    if ((uint32_t)(slot >> 32U) != value || slot == 0U) {
        return tit_colours_search(c, value, uses);
    }
    const uint32_t number = (uint32_t)slot - 1U;
    c->uses[number] += uses;
    return number;
}

/* The same for each of some values, which are mostly unlike those beside them. False when memory runs out. */
bool tit_colours_add_row(tit_colours *c, const uint32_t *values, uint32_t count, uint32_t uses, uint16_t *numbers);

/* The same for a value that is not counted. */
static inline uint32_t tit_colours_find(tit_colours *c, uint32_t value) {
    const uint64_t slot = c->slots[tit_colours_slot(c, value)];
    const bool is_there = (uint32_t)(slot >> 32U) == value && slot != 0U;
    return __builtin_expect(is_there, 1) ? (uint32_t)slot - 1U : tit_colours_search(c, value, 0U);
}

/*
 * Where each of count values stands in a palette. The most used come first. Those further back that are used about
 * equally often stand beside those that are most like them, which makes the palette itself smaller. The channels of a
 * value have this many bits, red lowest, or blue when they are swapped. rank has room for all. False when memory runs
 * out.
 */
bool tit_rank_colours(const uint32_t *values, const uint32_t *uses, uint32_t count, uint32_t bits, bool is_swapped,
                      uint32_t *rank);

#endif
