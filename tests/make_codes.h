#ifndef TIT_MAKE_CODES_H
#define TIT_MAKE_CODES_H

#include "read_guard.h"

#include "ans.h"
#include "entropy.h"

/*
 * Random files for the tests: where chance comes from, and numbers written with any entropy code that the format has.
 * A maker owns all memory that is taken for a file, and ends the program when there is none.
 */
enum {
    MAKE_CODES = 16,
    MAKE_ALPHABET = 1 << 12,
};

typedef struct make_block {
    struct make_block *next;
} make_block;

typedef struct maker {
    uint64_t state;
    uint32_t rough; /* one in about this many numbers is replaced by another one; 0 makes sound files */
    make_block *blocks;
    tit_guard guard;
    tit_code_scratch scratch;
} maker;

void maker_open(maker *m, uint64_t seed, uint32_t rough);
void maker_close(maker *m);
void *make_alloc(maker *m, size_t count, size_t size); /* zeros */
uint32_t make_pick(maker *m, uint32_t count); /* a number below count */
bool make_chance(maker *m, uint32_t one_in);
uint32_t make_damage(maker *m, uint32_t value); /* mostly gives it back */

/* Fields of headers. A number that fits more than one way is written in any of them. */
void make_put(maker *m, tit_bits *w, uint32_t value, uint32_t bits);
void make_put_u32(maker *m, tit_bits *w, const tit_u32 *field, uint32_t value);
void make_put_u64(maker *m, tit_bits *w, uint32_t value); /* up to 272 */
void make_append(maker *m, tit_bits *w, const tit_bits *more);

typedef struct make_number {
    uint32_t context;
    uint32_t value; /* or how many numbers are copied */
    uint32_t distance; /* of a copy, as it is written; copies stand only in the second list */
    bool is_copy;
} make_number;

typedef struct make_numbers {
    make_number *items;
    uint32_t count;
    uint32_t capacity;
    uint32_t width; /* that near distances are measured in, or 0 */
    make_number *steps; /* the same with copies */
    uint32_t step_count;
} make_numbers;

typedef struct make_code {
    tit_uint_config config;
    tit_prefix_code *prefix;
    tit_ans_code *ans;
} make_code;

typedef struct make_codes {
    uint32_t contexts;
    uint32_t count;
    bool copies;
    bool is_prefix;
    uint32_t log_alphabet;
    uint32_t first_length;
    uint32_t min_length;
    tit_uint_config length_config;
    uint8_t *map;
    make_code codes[MAKE_CODES];
} make_codes;

void make_add(maker *m, make_numbers *list, uint32_t context, uint32_t value);

typedef struct make_rules {
    const uint32_t *twins; /* for each context the first one that has to share its code, perhaps itself; or null */
    bool suits_lanes; /* ANS codes with this many low bits in each token */
    uint32_t low_bits;
    bool has_no_copies;
    bool repeats_last; /* copies only of the last number */
    bool suits_levels; /* the same with prefix codes */
} make_rules;

/* Picks codes for some streams together and writes them; then each stream can be put. rules may be null. */
void make_put_codes(maker *m, tit_bits *w, make_numbers *const *lists, uint32_t count, uint32_t contexts,
                    const make_rules *rules, make_codes *codes);
void make_put_stream(maker *m, tit_bits *w, const make_codes *codes, const make_numbers *list);

/* Both for a single stream. */
void make_put_numbers(maker *m, tit_bits *w, make_numbers *list, uint32_t contexts);

#endif
