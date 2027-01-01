#ifndef TIT_READ_PAIRS_PLAN_H
#define TIT_READ_PAIRS_PLAN_H

#include "pair_order.h"
#include "read_frame.h"
#include "read_streams.h"

/*
 * What files of photo_pairs.h have in common, as far as read_pairs.c relies on it: their tree, the order of pairs, and
 * codes short enough for one look into a small table.
 */
enum {
    TIT_FIRST_BITS = 9, /* of a stream that tell the code of a number of the first channel, but not its raw bits */
    TIT_PAIR_CODE_LOOK = 10, /* and that of a pair */
    TIT_PAIR_MOST_LISTED = TIT_PAIRS + TIT_PAIR_OTHERS, /* by a palette */

    /* An entry of a table: all bits of a number, those of its code, and then, except for others: */
    TIT_ENTRY_BITS_MASK = 31,
    TIT_ENTRY_CODE_SHIFT = 8,
    TIT_ENTRY_CODE_MASK = 15,
    TIT_ENTRY_WIDTH_SHIFT = 12, /* the raw bits that belong to the first difference */
    TIT_ENTRY_OTHER = 1 << 15,
    TIT_ENTRY_BASE_SHIFT = 16, /* two bytes to which raw bits are added, or a number of 16 bits */
    TIT_ENTRY_NONE = INT16_MAX, /* such a number for what is left to the general way; the raw bits are taken for none */
};

typedef struct tit_pairs_plan {
    const tit_codes *codes;
    uint32_t listed; /* pairs that each palette has room for */
    uint32_t row_codes[2]; /* of a palette */
    uint16_t order[2][TIT_PAIRS]; /* the numbers that the rows of a palette begin with, as the stream has them */
    uint32_t first[TIT_PAIR_LEVELS << TIT_FIRST_BITS];
    uint32_t pairs[TIT_PAIR_LEVELS << TIT_PAIR_CODE_LOOK];
} tit_pairs_plan;

#if TIT_VECTORS
/* The frame has the shape of a photograph; see tit_lane_plan_open. plan stays null for other codes and trees. */
titellus_status tit_pairs_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_pairs_plan **plan);
void tit_pairs_plan_close(tit_guard *guard, tit_pairs_plan *plan);

/* Pairs that a group lists, the first difference in the lower half of each. */
typedef struct tit_other_pairs {
    uint32_t of[TIT_PAIR_OTHERS];
} tit_other_pairs;

/*
 * Reads the front of a group and its palette. False for one that is broken or unlike those of photo_pairs.h. numbers
 * is room for all numbers of a palette, zeros before the first group.
 */
bool tit_pairs_open_group(const tit_frame_context *c, const tit_read_frame *frame, const tit_pairs_plan *plan,
                          uint32_t group, uint16_t numbers[4 * TIT_PAIR_MOST_LISTED], uint32_t *colour_type,
                          tit_other_pairs *others, tit_lane_stream *stream);
#endif

#endif
