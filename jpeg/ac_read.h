#ifndef TIJ_AC_READ_H
#define TIJ_AC_READ_H

#include "read_codes.h"
#include "vardct.h"

enum {
    TIJ_MOST_PASSES = 11,
    TIJ_MOST_SETS = 1 << 16, /* of codes that groups choose from */
};

/* How the coefficients of one pass are written. */
typedef struct tij_ac_pass {
    uint8_t orders[TIJ_CHANNELS][TIJ_COEFFICIENTS]; /* places in zigzag order */
    tit_codes codes;
    uint32_t shift; /* of all coefficients */
} tij_ac_pass;

/* What reading the groups of a frame needs. */
typedef struct tij_ac_frame {
    tij_block_contexts contexts;
    uint32_t sets; /* of codes */
    tij_ac_pass passes[TIJ_MOST_PASSES];
    tij_shifts shifts;
    tij_component *components[TIJ_CHANNELS]; /* null for a channel that has to be empty */
    uint32_t columns; /* of blocks in the whole frame */
    uint32_t rows;
    const uint8_t *low; /* context of the lowest frequencies of each block */
} tij_ac_frame;

/* Reads the contexts of blocks. */
titellus_status tij_ac_read_contexts(tit_guard *guard, tit_in *in, tij_block_contexts *contexts);

/* Reads the orders and codes of a pass. */
titellus_status tij_ac_read_pass(tit_guard *guard, tit_in *in, const tij_ac_frame *frame, tij_ac_pass *pass);

/* Adds what a pass holds of a group to its blocks. */
titellus_status tij_ac_read_group(tit_guard *guard, tit_in *in, const tij_ac_frame *frame, const tij_ac_pass *pass,
                                  uint32_t group);

#endif
