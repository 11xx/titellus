#ifndef TIJ_AC_WRITE_H
#define TIJ_AC_WRITE_H

#include "pool.h"
#include "symbols.h"
#include "vardct.h"

/* The channels of a JPEG as a frame holds them. */
typedef struct tij_channels {
    const tij_component *components[TIJ_CHANNELS]; /* null for a channel that is empty */
    const uint16_t *quants[TIJ_CHANNELS]; /* never null */
    int32_t dc_offsets[TIJ_CHANNELS]; /* that make up for samples of a JPEG starting at -128 */
    tij_shifts shifts;
    uint32_t columns; /* of blocks */
    uint32_t rows;
} tij_channels;

/* The DC of a channel at a block of the whole grid. */
static inline int32_t tij_dc_at(const tij_channels *ch, uint32_t c, uint32_t x, uint32_t y) {
    const tij_component *p = ch->components[c];
    if (p == NULL) {
        return 0;
    }
    const size_t block = (size_t)(y >> ch->shifts.y[c]) * p->columns + (x >> ch->shifts.x[c]);
    return p->blocks[block * TIJ_COEFFICIENTS] + ch->dc_offsets[c];
}

/* How the coefficients of a frame are written. */
typedef struct tij_ac {
    const tij_channels *channels;
    tij_block_contexts contexts;
    uint8_t orders[TIJ_CHANNELS][TIJ_COEFFICIENTS]; /* places in zigzag order */
    bool has_order[TIJ_CHANNELS]; /* one of its own */
    uint8_t *map; /* the code of each context */
    tit_codes codes;
    uint32_t *sums; /* the counts of the numbers in each code */
} tij_ac;

/* Decides how to write all coefficients. False when memory runs out; closing is up to the caller then too. */
bool tij_ac_open(tij_ac *ac, tit_pool *pool, const tij_channels *channels);
void tij_ac_close(tij_ac *ac);

/* Append what the format wants before all groups: the contexts of blocks, and the orders and codes. */
bool tij_ac_put_contexts(const tij_ac *ac, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch);
bool tij_ac_put_codes(tij_ac *ac, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch);

/* Appends the coefficients of up to TIT_STREAMS_AT_ONCE groups, each to an output of its own. */
bool tij_ac_put_groups(const tij_ac *ac, const uint32_t *groups, tit_bits *const *out, uint32_t count);

#endif
