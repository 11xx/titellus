#ifndef TIT_RELAY_H
#define TIT_RELAY_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * Long pieces of work that threads hand on to each other. Where there are seldom as many pieces as threads, or twice as
 * many, whoever has none would wait for the longest. So a thread lays its piece aside after a while, and goes on with
 * the one of which the most is left: all of them end at about the same time. As long as there is a new piece for every
 * thread, each is done to its end, and few are begun at once.
 */
enum {
    TIT_RELAY_PAIR = 2, /* pieces that a thread may take at once */
};

typedef enum tit_relay_state {
    TIT_RELAY_NEW = 0,
    TIT_RELAY_RESTING,
    TIT_RELAY_TAKEN,
    TIT_RELAY_DONE,
} tit_relay_state;

typedef struct tit_relay_piece {
    uint64_t left; /* about what it still costs, in any unit; whoever has taken it sets this, and 0 means done */
    uint32_t kind; /* two of one kind may be taken together, but 0 is always taken alone */
    const _Atomic bool *gate; /* or null; once begun, the piece cannot go on before this is true */
    tit_relay_state state; /* belongs to the relay */
} tit_relay_piece;

typedef struct tit_relay {
    tit_relay_piece *pieces; /* lent, with what each costs; the long ones first */
    uint32_t count;
    uint32_t threads;
    bool keeps; /* each thread ends one piece before the next, which takes the least memory */
    /* The rest belongs to the functions below. */
    pthread_mutex_t lock;
    pthread_cond_t wake;
    uint32_t next; /* the first new piece; those behind it are new, too */
    uint32_t unfinished;
    uint32_t working; /* threads that have taken some */
    uint32_t waiting;
    bool is_over;
} tit_relay;

void tit_relay_open(tit_relay *relay);
void tit_relay_close(tit_relay *relay);

/*
 * Gives the numbers of one or two pieces to work on, and waits for them if need be. Of the new ones, those up to last
 * may be begun, and all of them once there is no new one for every thread. 0 means that nothing is left for this thread
 * but, perhaps, new ones behind last: when all threads have been told so with the last piece of all, all are done,
 * unless the relay was ended.
 *
 * At first taken holds the pieces that this thread had before, had of them. It gets them again unless another is
 * clearly longer, since they are in its cache.
 */
uint32_t tit_relay_take(tit_relay *relay, uint32_t last, uint32_t taken[TIT_RELAY_PAIR], uint32_t had);

/* Lays them aside, or those down that are done. */
void tit_relay_give(tit_relay *relay, const uint32_t *taken, uint32_t count);

/* Has to be called after a gate has opened. */
void tit_relay_wake(tit_relay *relay);

/* Lets nobody take any more. */
void tit_relay_end(tit_relay *relay);

#endif
