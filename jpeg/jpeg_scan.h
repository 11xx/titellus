#ifndef TIJ_JPEG_SCAN_H
#define TIJ_JPEG_SCAN_H

#include "jpeg_data.h"

enum {
    TIJ_QUICK_BITS = 10, /* of a code, or of a code and the number behind it, that one look into a table finds */
};

/* A Huffman table ready for reading. */
typedef struct tij_decoder {
    uint32_t quick[1 << TIJ_QUICK_BITS];
    uint32_t ends[TIJ_CODE_LENGTHS + 2]; /* the code after the last one of each length, as the first of 16 bits */
    int32_t offsets[TIJ_CODE_LENGTHS + 1]; /* from a code to the place of its symbol */
    uint8_t symbols[256];
    bool is_set;
} tij_decoder;

/* False when the lengths leave no room for a code of ones, which JPEG keeps free. */
bool tij_decoder_open(const tij_huffman *table, tij_decoder *decoder);

typedef struct tij_decoders {
    tij_decoder dc[TIJ_HUFFMAN_SLOTS];
    tij_decoder ac[TIJ_HUFFMAN_SLOTS];
} tij_decoders;

/*
 * Reads the coded part of the last scan of a JPEG, which starts at data + *at, and goes on behind it. Anything that
 * cannot be made again from the coefficients and the notes about the scan is a TITELLUS_UNSUPPORTED or
 * TITELLUS_DAMAGED.
 */
titellus_status tij_scan_read(tit_guard *guard, tij_jpeg *jpeg, const tij_decoders *decoders, const uint8_t *data,
                              size_t size, size_t *at);

#endif
