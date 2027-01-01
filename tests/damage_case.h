#ifndef TIT_DAMAGE_CASE_H
#define TIT_DAMAGE_CASE_H

#include <stddef.h>
#include <stdint.h>

#include "titellus.h"

enum {
    DAMAGE_MEMORY = 1 << 26,
};

/*
 * Reads a file that may be broken in any way: its profile, then as a whole, and as a rectangle with two threads. Ends
 * the program when both succeed and differ. choice picks the rectangle and the depth of the samples. Gives the status
 * of the first reading.
 */
titellus_status damage_case(const uint8_t *data, size_t size, uint32_t choice);

#endif
