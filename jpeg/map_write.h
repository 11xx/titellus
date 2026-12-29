#ifndef TIJ_MAP_WRITE_H
#define TIJ_MAP_WRITE_H

#include "pool.h"
#include "entropy.h"

/* Appends the list that gives each context its code, in the shortest of a few ways. False when memory runs out. */
bool tij_map_write(const uint8_t *map, uint32_t contexts, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch);

#endif
