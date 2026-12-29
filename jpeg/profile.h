#ifndef TIJ_PROFILE_H
#define TIJ_PROFILE_H

#include <stddef.h>
#include <stdint.h>

/* What reading and writing share of how JPEG XL packs colour profiles. */
enum {
    TIJ_PROFILE_HEADER = 128,
    TIJ_PROFILE_CONTEXTS = 41,
    TIJ_PROFILE_MOST = 1 << 22, /* bytes that the level of plain files allows */
};

/* Fills in what the header of a profile of this size is expected to say. */
void tij_profile_guess(uint8_t header[TIJ_PROFILE_HEADER], size_t size);

/* Changes what is expected of the byte at this place by those before it, which are known. */
void tij_profile_correct(uint8_t header[TIJ_PROFILE_HEADER], const uint8_t *profile, size_t at);

/* The context of a byte of the packed profile, from its place and the two before it. */
uint32_t tij_profile_context(size_t at, uint32_t last, uint32_t former);

#endif
