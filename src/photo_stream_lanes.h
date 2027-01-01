#ifndef TIT_PHOTO_STREAM_LANES_H
#define TIT_PHOTO_STREAM_LANES_H

#include "photo_stream.h"

/*
 * Writes eight or sixteen streams at once, a state in each lane. They grow from their ends, a part at a time, so the
 * numbers of a part may be made just before they are written. Needs AVX2. The bytes are those of tit_stream_write. Each
 * state waits for what it looks up, so that sixteen take little longer than eight.
 */
enum {
    TIT_STREAM_LANES = 8,
    TIT_MOST_STREAM_LANES = 2 * TIT_STREAM_LANES,
};

typedef struct tit_lane_codes {
    uint64_t symbols[TIT_PHOTO_MAX_CODES << TIT_PHOTO_NUMBER_BITS]; /* for each packed number, how it changes a state */
    const uint16_t *places; /* those of the codes that these were made from */
} tit_lane_codes;

void tit_lanes_prepare(tit_lane_codes *lanes, const tit_stream_codes *codes, uint32_t count);

/* Puts the last count numbers that are still missing in front of what each of the first eight streams, or of all, has. */
void tit_lanes_put(const tit_lane_codes *lanes, const tit_stream_codes *codes,
                   const tit_packed *const numbers[TIT_MOST_STREAM_LANES], bool all, size_t count,
                   tit_backward ends[TIT_MOST_STREAM_LANES]);

#endif
