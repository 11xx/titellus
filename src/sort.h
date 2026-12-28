#ifndef TIT_SORT_H
#define TIT_SORT_H

#include <stddef.h>
#include <stdint.h>

/*
 * Sorts keys by their bits from first_bit to before last_bit, and leaves those that agree in them in their order. The
 * scratch memory has room for as many keys.
 */
void tit_sort_keys(uint64_t *keys, uint64_t *scratch, size_t count, uint32_t first_bit, uint32_t last_bit);

#endif
