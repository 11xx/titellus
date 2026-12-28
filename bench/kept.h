#ifndef BENCH_KEPT_H
#define BENCH_KEPT_H

#include <stdbool.h>
#include <stdint.h>

#include "bench.h"
#include "turns.h"

/*
 * Results of slow entries, kept in a file of tab-separated lines with the load of their time. One counts for the same
 * entry, reader, memory limit and picture. A finished one counts for time limits that it keeps, and one that took too
 * long for limits up to the one it broke. A failure takes back the results before it.
 */
bool kept_find(const char *path, const bench_entry *entry, uint64_t picture_hash, const turn_limits *limits,
               turn_sample *out);
bool kept_add(const char *path, const bench_entry *entry, uint64_t picture_hash, const turn_limits *limits,
              const turn_sample *sample);

#endif
