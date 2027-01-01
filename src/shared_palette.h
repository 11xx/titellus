#ifndef TIT_SHARED_PALETTE_H
#define TIT_SHARED_PALETTE_H

#include "pool.h"

/*
 * One palette for a picture whose groups then list places in it instead of colours. It is sorted, so such a list is
 * made of a few sorted runs and takes few bits. Colours are keys here: numbers that sort by green, then red, then blue,
 * then alpha.
 */
enum {
    TIT_KEY_BITS = 38,
    TIT_KEY_SHARES = 32, /* the keys are shared out by their highest bits */
    TIT_RED_STEPS = 16, /* that are told apart when a key is looked for */
};

/* A key's channels lie 256 above their values, which may be negative; alpha is as it is. */
static inline uint64_t tit_colour_key(int32_t red, int32_t green, int32_t blue, int32_t alpha) {
    return (uint64_t)(uint32_t)(green + 256) << 28U | (uint64_t)(uint32_t)(red + 256) << 18U |
           (uint64_t)(uint32_t)(blue + 256) << 8U | (uint32_t)alpha;
}

static inline int16_t tit_key_channel(uint64_t key, uint32_t channel) {
    static const uint8_t shifts[3] = {18U, 28U, 8U};
    return (int16_t)((channel < 3U) ? (int32_t)(key >> shifts[channel] & 0x3FFU) - 256 : (int32_t)(key & 0xFFU));
}

typedef struct tit_key_list {
    const uint64_t *keys;
    uint32_t count;
} tit_key_list;

typedef struct tit_shared_palette {
    uint64_t *keys; /* sorted, each one once */
    uint32_t count;
    uint32_t *starts; /* of the keys with each green and a few bits of red, in a row */
    uint32_t least_green;
    uint32_t least_red;
    uint32_t red_shift; /* what is left of a red above the least one is below TIT_RED_STEPS */
} tit_shared_palette;

/* False when memory runs out. */
bool tit_join_palettes(tit_shared_palette *p, tit_pool *pool, const tit_key_list *lists, uint32_t count);

void tit_drop_palette(tit_shared_palette *p);

/* Where these keys are, which all have to be there. */
void tit_find_places(const tit_shared_palette *p, const uint64_t *keys, uint32_t count, uint32_t *places);

#endif
