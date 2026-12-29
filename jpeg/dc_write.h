#ifndef TIJ_DC_WRITE_H
#define TIJ_DC_WRITE_H

#include "ac_write.h"
#include "follow_choose.h"

/*
 * What a frame holds beside the coefficients of its blocks: the lowest frequencies, that all blocks are alike, and the
 * tables of quantisation. All of it is coded like pixels, with one tree that tells these apart.
 */
typedef struct tij_dc {
    const tij_channels *channels;
    const tij_factors *factors;
    uint32_t groups;
    tit_tree tree;
    tit_symbols *groups_of; /* the lowest frequencies of each group */
    tit_symbols *factors_of; /* and its factors between channels */
    tit_counts *counts; /* of all of them */
    tit_symbols quants;
    tit_codes codes;
} tij_dc;

/* Finds all numbers. False when memory runs out; closing is up to the caller then too. */
bool tij_dc_open(tij_dc *dc, tit_pool *pool, const tij_channels *channels, const tij_factors *factors);
void tij_dc_close(tij_dc *dc);

/* Appends the tree and the codes. */
bool tij_dc_put_codes(tij_dc *dc, tit_bits *out, tit_pool *pool, tit_code_scratch *scratch);

/* Appends one group of the lowest frequencies with all that belongs to it. */
bool tij_dc_put_group(const tij_dc *dc, uint32_t group, tit_bits *out);

/* Appends the tables of quantisation. */
bool tij_dc_put_quants(const tij_dc *dc, tit_bits *out);

uint32_t tij_low_group_count(const tij_channels *channels);

#endif
