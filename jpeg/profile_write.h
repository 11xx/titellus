#ifndef TIJ_PROFILE_WRITE_H
#define TIJ_PROFILE_WRITE_H

#include "pool.h"
#include "entropy.h"

/* Appends a colour profile as a JPEG XL file carries it behind the header of the picture. False when memory runs out. */
bool tij_profile_write(const uint8_t *profile, size_t size, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch);

#endif
