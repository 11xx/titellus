#ifndef TIT_READ_LEAF_PARTS_H
#define TIT_READ_LEAF_PARTS_H

#include "read_questions.h"

/*
 * Leaf sets for trees of more leaves than fit into a set. The tree is cut into parts of up to 64 leaves. For each level
 * of each value, a first table tells the parts that may hold the leaf, and one more table for each 64 leaves tells
 * those of them that may be it. What all levels allow in the first table names the table to go on with.
 */
enum {
    TIT_PART_TABLES = 64, /* at most, besides the first one */
    TIT_PART_ANSWERS = 64, /* for each of them */
};

typedef struct tit_leaf_parts {
    uint32_t tables; /* besides the first one */
    uint32_t sets; /* in each table */
    uint32_t predictors; /* a bit for each one */
    uint32_t earlier; /* channels that are asked about and there */
    uint32_t starts[TIT_PART_TABLES]; /* for each part, of its table, in sets */
    uint32_t first_answers[TIT_PART_TABLES]; /* for each part, of its table */
    tit_leaf_answer *answers; /* of each bit of each table */
    tit_set_stretch *rows;
    tit_set_stretch *columns; /* or null when nothing asks for them */
    /* For each value, from -TIT_SET_REACH on, the place of its set in each table. */
    uint16_t levels[TIT_SET_AXES][TIT_SET_VALUES];
    uint64_t sets_of[];
} tit_leaf_parts;

/* parts stays null when the tables would become too large. */
titellus_status tit_leaf_parts_open(tit_guard *guard, const tit_questions *questions, uint32_t log_alphabet,
                                    tit_leaf_parts **parts);
void tit_leaf_parts_close(tit_guard *guard, tit_leaf_parts *parts);

#endif
