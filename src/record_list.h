#ifndef TIT_RECORD_LIST_H
#define TIT_RECORD_LIST_H

#include "entropy.h"

/* A list of patches that is put together anew: boxes of sheets, and then those of a picture that is kept. */
typedef struct tit_listed_place {
    uint32_t x;
    uint32_t y;
} tit_listed_place;

typedef struct tit_listed_box {
    uint32_t slot;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t first; /* of its places */
    uint32_t count;
    bool replaces; /* what lies below, instead of being added to it */
} tit_listed_box;

/* Appends the list to out, whose memory is from malloc. False when memory runs out. */
bool tit_put_listed(tit_bits *out, const tit_listed_box *boxes, uint32_t count, const tit_listed_place *places);

#endif
