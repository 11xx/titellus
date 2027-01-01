#ifndef TIT_READ_NUMBERS_H
#define TIT_READ_NUMBERS_H

#include "read_streams.h"
#include "read_tints.h"

/*
 * Reads groups of palette numbers side by side, one in each lane of one or two vectors of eight. The groups may share a
 * palette or bring one each. Leaves come out of a table of cells; copies are rare in them, and their lanes take numbers
 * from what was read before while the others go on. Groups that do not fit, or are broken, are left to the general way.
 */
typedef struct tit_number_plan tit_number_plan;

/* plan stays null when the frame, or the processor, does not allow it. */
titellus_status tit_number_plan_open(const tit_frame_context *c, const tit_read_frame *frame, tit_number_plan **plan);
void tit_number_plan_close(tit_guard *guard, tit_number_plan *plan);

/* Up to eight groups that are read some rows at a time, by one thread after another if need be. */
typedef struct tit_number_set tit_number_set;

enum {
    TIT_NUMBER_SETS = 2, /* that can go side by side, each at nearly the speed of one alone */
};

/* Where the pixels of a group go. */
typedef struct tit_number_target {
    uint8_t *to; /* the first pixel of part */
    ptrdiff_t stride;
    size_t high; /* bytes from a row to the upper halves of its samples, or 0 when these are not wanted */
    uint32_t pixel_bytes; /* 3 or 4 */
    tit_area part; /* of the group: only these pixels are written */
} tit_number_target;

/* Closing the set is up to the caller, also when this fails. */
titellus_status tit_number_set_open(const tit_frame_context *c, const tit_read_frame *frame,
                                    const tit_number_plan *plan, const uint32_t *groups, uint32_t count,
                                    tit_number_set **set);
void tit_number_set_close(tit_guard *guard, tit_number_set *set);

/* How many rows are left to be read, and to be stored. */
uint32_t tit_number_set_rows(const tit_number_set *set, uint32_t *stored);

/* Reads up to so many more rows of each set. */
void tit_number_sets_read(tit_number_set *const sets[TIT_NUMBER_SETS], uint32_t count, uint32_t rows);

/*
 * Writes up to so many more of the rows that were read, each group to its own target. shared holds the tints of the
 * palette that groups share, or none when they cannot be made, and has to be the same each time.
 */
titellus_status tit_number_set_store(tit_guard *guard, tit_number_set *set, const tit_tint_kind *kind,
                                     const tit_tints *shared, const tit_number_target *targets, uint32_t rows);

/* After the last row: tells the groups that were sound. The others have to be read the general way. */
void tit_number_set_check(const tit_number_set *set, bool done[TIT_LANES]);

#endif
