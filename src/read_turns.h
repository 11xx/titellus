#ifndef TIT_READ_TURNS_H
#define TIT_READ_TURNS_H

#include <stdatomic.h>

#include "read_lanes.h"
#include "read_numbers.h"

/*
 * Groups of palette numbers that threads read in turns. Eight go side by side in a set, and there are seldom as many
 * sets as threads, or twice as many: whoever had none to read would wait for the rest of them. So a thread can lay a
 * set aside after some rows, and another one goes on with it. Which thread reads which set is up to the caller.
 */
typedef struct tit_turns tit_turns;

enum { TIT_TURN_PARTS = 1024 /* that a whole set counts as */ };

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

/* sets holds so many sets. Null when memory runs out. */
tit_turns *tit_turns_open(const tit_frame_context *c, tit_read_frame *frame, const tit_turns_set *sets, uint32_t count,
                          const tit_tint_kind *kind, const tit_turns_way *way);
void tit_turns_close(tit_turns *turns);

/*
 * Reads and mixes the colours that all groups share, or pick from, unless a thread has begun to do so before. Each
 * thread has to call this before it reads a set. True when sets that wait for the colours may go on.
 */
bool tit_turns_prepare(tit_turns *turns);

/* What is left of a set. One that waits has been read, and has to rest until the gate is open. */
typedef struct tit_turns_rest {
    uint32_t parts;
    bool waits;
} tit_turns_rest;

const _Atomic bool *tit_turns_gate(const tit_turns *turns);

/* Takes one set or two some rows further. No other thread may be at them. */
titellus_status tit_turns_go_on(tit_turns *turns, const uint32_t *sets, uint32_t count, tit_turns_rest *rest);

#endif
