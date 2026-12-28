#ifndef BENCH_PLACE_H
#define BENCH_PLACE_H

#include <stdbool.h>

/*
 * A directory in /dev/shm for what codecs write. It disappears with the bench, also when the bench is killed: a
 * process beside it waits for its end and for that of every child, and then removes the directory.
 */
bool place_open(void);

/* An empty directory for one child, which place_clear removes with everything in it. NULL when it cannot be made. */
const char *place_make(void);
void place_clear(void);

#endif
