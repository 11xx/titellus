#ifndef TIT_PROFILE_H
#define TIT_PROFILE_H

#include "entropy.h"
#include "pool.h"

/*
 * ICC profiles as the format holds them: numbers that say how long the profile is and how it is put together, commands
 * for that, and the bytes that they use up. The first 128 bytes are less what they most likely are.
 */
enum {
    TIT_PROFILE_HEADER = 128,
    TIT_PROFILE_CONTEXTS = 41,
    TIT_MOST_PROFILE = 1 << 28, /* bytes */
};

/* What to look for a byte of the coded form in, by its place and the two before it. */
uint32_t tit_profile_context(uint64_t place, uint32_t last, uint32_t second_last);

/* What the byte at a place of the header most likely is, by those before it and the size of the profile. */
uint8_t tit_guess_profile_byte(const uint8_t *before, uint32_t place, uint32_t size);

/* Whether these bytes look like a profile for pictures of colour, or of grey. */
bool tit_is_profile(const uint8_t *bytes, size_t size, bool is_grey);

/* Appends a profile. False when memory runs out. */
bool tit_put_profile(tit_bits *out, tit_pool *pool, const uint8_t *bytes, size_t size);

#endif
