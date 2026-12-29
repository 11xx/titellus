#ifndef TIJ_CLUSTER_H
#define TIJ_CLUSTER_H

#include <stdbool.h>
#include <stdint.h>

enum {
    TIJ_TOKENS = 64, /* of a number, which is more than the largest one needs */
    TIJ_MOST_CODES = 128,
};

/*
 * Shares out contexts among few codes, so that the numbers and the descriptions of the codes take few bits together.
 * counts holds TIJ_TOKENS counts for each context. Fills map, and sums with the counts of each code, for which there
 * has to be room for TIJ_MOST_CODES. False when memory runs out.
 */
bool tij_cluster(const uint32_t *counts, uint32_t contexts, uint8_t *map, uint32_t *sums, uint32_t *codes);

/* About what the numbers and the description of one code take, in bits. */
float tij_counts_cost(const uint32_t *counts);

#endif
