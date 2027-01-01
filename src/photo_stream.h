#ifndef TIT_PHOTO_STREAM_H
#define TIT_PHOTO_STREAM_H

#include "ans.h"
#include "photo_plan.h"
#include "pool.h"

/* Writes the numbers of whole groups in the codes of a plan. */
enum {
    TIT_STREAMS = 4, /* written at once, because each symbol has to wait for the one before in its stream */
};

/* A number to be written, with its code above TIT_PHOTO_NUMBER_BITS. */
typedef uint16_t tit_packed;

typedef struct tit_stream_symbol {
    uint64_t reciprocal;
    uint32_t limit; /* a state above this gives up 16 bits first */
    uint32_t freq;
    uint32_t first; /* where its places start among those of all codes */
    uint32_t raw_bits;
} tit_stream_symbol;

typedef struct tit_stream_codes {
    tit_stream_symbol symbols[TIT_PHOTO_MAX_CODES << TIT_PHOTO_LOG_TOKENS];
    uint16_t places[TIT_PHOTO_MAX_CODES * TIT_ANS_SCALE];
    uint16_t symbol_of[TIT_PHOTO_MAX_CODES << TIT_PHOTO_NUMBER_BITS]; /* a packed number, which has one */
} tit_stream_codes;

/* Appends what the codes of a plan look like, and prepares them. False when memory runs out. */
bool tit_stream_put_codes(tit_bits *out, tit_pool *pool, const tit_photo_plan *plan, tit_stream_codes *codes);

/* A stream that grows from its end towards its start, as the code demands. */
typedef struct tit_backward {
    uint8_t *at;
    uint64_t bits;
    uint32_t count;
    uint32_t state;
} tit_backward;

/* Puts numbers in front of what is there, the last one first. */
void tit_backward_put(tit_backward *b, const tit_stream_codes *codes, const tit_packed *numbers, size_t count);

/*
 * Appends a stream that ended where its memory does, with all bits moved by those that stand in the last byte of its
 * header. False when memory runs out.
 */
bool tit_backward_append(tit_bits *out, tit_backward *b, const uint8_t *end);

typedef struct tit_stream {
    const tit_packed *numbers;
    size_t count;
    bool is_sparse; /* has long runs of one number */
    uint8_t *room; /* tit_stream_room bytes */
    tit_bits *out; /* holds what comes before */
    bool failed; /* memory ran out */
} tit_stream;

size_t tit_stream_room(size_t count);

/* Appends the streams, some of which may be empty, and fills up their last bytes. */
void tit_stream_write(const tit_stream_codes *codes, tit_stream streams[TIT_STREAMS], bool plain);

#endif
