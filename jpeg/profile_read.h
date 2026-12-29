#ifndef TIJ_PROFILE_READ_H
#define TIJ_PROFILE_READ_H

#include "read_bits.h"
#include "read_guard.h"

/* Reads the colour profile that a file carries behind the header of the picture, into memory of the guard. */
titellus_status tij_profile_read(tit_guard *guard, tit_in *in, uint8_t **profile, size_t *size);

#endif
