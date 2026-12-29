#ifndef TIT_SLOPE_STREAM_H
#define TIT_SLOPE_STREAM_H

#include "symbols.h"

/*
 * Writes the numbers of deep photographs, several streams in turns. A number is one word: its raw bits, its token above
 * them, and its code on top, so that the last two together are the place of its symbol in one table.
 */
enum {
    TIT_SLOPE_TOKEN_SHIFT = 17,
    TIT_SLOPE_CODE_SHIFT = 24,
    TIT_SLOPE_TOKENS = 1 << (TIT_SLOPE_CODE_SHIFT - TIT_SLOPE_TOKEN_SHIFT), /* of each code */
    TIT_SLOPE_STREAMS = 4, /* at once, because each number has to wait for the one before in its stream */
    TIT_SLOPE_CHUNK = 512, /* numbers of a stream that can be put at once */
    TIT_SLOPE_NUMBER_BYTES = 5, /* that a number takes at most */
    TIT_SLOPE_SLACK = 16, /* bytes more that a stream takes at most */
};

static const tit_uint_config tit_slope_config = {.split = 4, .msb = 2, .lsb = 0};

static inline uint32_t tit_slope_raw_bits(uint32_t token) {
    const uint32_t split = 1U << tit_slope_config.split;
    const uint32_t least = tit_slope_config.split - tit_slope_config.msb;
    return (token < split) ? 0U : ((token - split) >> tit_slope_config.msb) + least;
}

typedef struct tit_slope_symbol {
    uint64_t reciprocal;
    uint32_t freq; /* a state gives up 16 bits first when its highest 12 are no less */
    uint32_t first; /* where its places start among those of all codes */
} tit_slope_symbol;

typedef struct tit_slope_codes {
    tit_slope_symbol *symbols;
    uint16_t *places;
    bool are_short; /* two numbers with what the state gives up always fit in a word */
} tit_slope_codes;

/* Prepares codes that have been written, for tokens below this one. False when memory runs out. */
bool tit_slope_codes_open(tit_slope_codes *slope_codes, const tit_codes *codes, uint32_t tokens);
void tit_slope_codes_close(tit_slope_codes *slope_codes);

/* A stream that grows from its end towards its start, as the code demands. */
typedef struct tit_slope_end {
    uint8_t *at;
    uint64_t bits;
    uint32_t count;
    uint32_t state;
} tit_slope_end;

/* A stream without numbers that ends before this place. */
tit_slope_end tit_slope_stream_start(uint8_t *end);

/* Puts up to TIT_SLOPE_CHUNK numbers before what each of up to TIT_SLOPE_STREAMS streams has. */
void tit_slope_stream_put(const tit_slope_codes *codes, const uint32_t *const *numbers, uint32_t count,
                          tit_slope_end *streams, uint32_t stream_count);

/* Appends a stream, which was started before end, and fills up its last byte. False when memory runs out. */
bool tit_slope_stream_append(tit_bits *out, tit_slope_end *stream, const uint8_t *end);

#endif
