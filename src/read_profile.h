#ifndef TIT_READ_PROFILE_H
#define TIT_READ_PROFILE_H

#include "read_bits.h"
#include "read_guard.h"

/* The coded form of a colour profile, which the guard's memory holds. */
typedef struct tit_coded_profile {
    uint8_t *bytes;
    uint64_t size;
} tit_coded_profile;

/*
 * Steps over the colour profile that a file may carry behind the header of the picture. Where coded is not null, it
 * gets what was stepped over, which has to be freed.
 */
titellus_status tit_profile_skip(tit_guard *guard, tit_in *in, tit_coded_profile *coded);

/* Puts the profile together, in memory that belongs to malloc. */
titellus_status tit_profile_decode(tit_guard *guard, const tit_coded_profile *coded, uint8_t **profile, size_t *size);

#endif
