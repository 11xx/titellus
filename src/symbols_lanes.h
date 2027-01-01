#ifndef TIT_SYMBOLS_LANES_H
#define TIT_SYMBOLS_LANES_H

#include "symbols.h"

/*
 * Writes the symbols of eight streams at once, a state in each lane. Needs AVX2. The bytes are those that the streams
 * get one by one.
 */
enum {
    TIT_SYMBOL_LANES = 8,
    TIT_LANE_TOKENS = 256,
};

/* A stream that is being written, last symbol first. */
typedef struct tit_stream_end {
    tit_tail tail;
    const tit_symbol *items;
    size_t left; /* symbols */
} tit_stream_end;

/* How a symbol changes a state: the reciprocal of its frequency, rounded down, and where its places start below that. */
typedef struct tit_lane_symbol {
    uint32_t reciprocal;
    uint32_t rest;
} tit_lane_symbol;

typedef struct tit_symbol_lanes {
    uint32_t start_of[TIT_MAX_CONTEXTS]; /* of the code of each context, in symbols */
    const uint16_t *places; /* those of the first code */
    tit_lane_symbol *symbols; /* code by code */
} tit_symbol_lanes;

/* False when memory runs out. */
bool tit_symbol_lanes_open(tit_symbol_lanes *lanes, const tit_codes *codes);
void tit_symbol_lanes_close(tit_symbol_lanes *lanes);

/* Writes the last count symbols of each stream, a multiple of eight. A null stream leaves its lane idle. */
void tit_symbol_lanes_put(const tit_symbol_lanes *lanes, tit_stream_end *const streams[TIT_SYMBOL_LANES], size_t count);

#endif
