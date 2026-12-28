#ifndef BENCH_TURNS_H
#define BENCH_TURNS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bench.h"

enum {
    TURNS_MOST_ROUNDS = 99,
};

/* The numbers stand in the file of kept results. */
typedef enum turn_status {
    TURN_OK = 0,
    TURN_FAILED = 1,
    TURN_UNSUPPORTED = 2,
    TURN_WRONG_PIXELS = 3,
    TURN_TOO_SLOW = 4,
    TURN_CRASHED = 5,
    TURN_STUCK_LOADING = 6,
    TURN_STUCK_CHECKING = 7,
} turn_status;

/* Milliseconds of one call on the wall clock and of all threads of the process together. */
typedef struct turn_time {
    double wall;
    double cpu;
} turn_time;

typedef struct turn_sample {
    turn_status status;
    uint64_t bytes;
    turn_time write;
    turn_time read;
    double load; /* average of the last minute when the turn ended, NAN when nobody noted it */
} turn_sample;

typedef struct turn_limits {
    double seconds; /* for a write and a read together */
    uint64_t memory; /* bytes a process may hold of its own; an entry that needs more fails or crashes */
} turn_limits;

/* The load average of the last minute. */
double turn_load(void);

const char *turn_status_name(turn_status status);

/*
 * One write and one read in a new process, and the comparison of what was read with the picture. Only the two calls
 * count for the time limit. Loading before them and the comparison after them have a long limit of their own.
 */
turn_sample turn_take(const bench_entry *entry, const bench_picture *picture, const turn_limits *limits);

/*
 * Which of `count` entries takes the turn at `place` of a round. Rounds start at different entries, and every second
 * one goes backwards, so an entry changes its place and its neighbours.
 */
size_t turn_order(uint32_t round, uint32_t rounds, size_t count, size_t place);

#endif
