#ifndef TIT_READ_TURNS_H
#define TIT_READ_TURNS_H

#include "read_lanes.h"
#include "read_numbers.h"

/*
 * Threads that read the groups of a frame of palette numbers in turns. Eight groups go side by side in a set, and there
 * are seldom as many sets as threads, or twice as many: whoever had none to read would wait for the rest of them. So a
 * thread lays its set aside after some rows, and goes on with the one of which the most is left.
 */
typedef struct tit_turns tit_turns;

/* What the sets are part of. Each function is called once for a set. */
typedef struct tit_turns_way {
    void *context;
    /* Before the first pixel: says where the groups go. */
    void (*start)(void *context, uint32_t set, tit_number_target targets[TIT_LANES]);
    /* After the last one: reads the groups that are not done the general way. */
    titellus_status (*finish)(void *context, uint32_t set, const bool done[TIT_LANES]);
} tit_turns_way;

/* The groups of a set lie in the caller's memory for as long as the turns last. */
typedef struct tit_turns_set {
    const uint32_t *groups;
    uint32_t count;
} tit_turns_set;

/*
 * sets holds so many sets. Without evens, each is read to its end before the next one is opened, which takes the least
 * memory. Null when memory runs out.
 */
tit_turns *tit_turns_open(const tit_frame_context *c, tit_read_frame *frame, const tit_turns_set *sets, uint32_t count,
                          uint32_t threads, bool evens, const tit_tint_kind *kind, const tit_turns_way *way);
void tit_turns_close(tit_turns *turns);

/*
 * Reads until no set is left that no other thread is at, or something fails. When all threads that were in here have
 * left again, either all sets are done or the guard has noted a failure.
 */
void tit_turns_help(tit_turns *turns);

#endif
