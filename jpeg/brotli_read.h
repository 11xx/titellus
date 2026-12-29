#ifndef TIJ_BROTLI_READ_H
#define TIJ_BROTLI_READ_H

#include "read_guard.h"

/*
 * Unpacks a Brotli stream (RFC 7932) into memory of the guard. A stream that gives more bytes than most is damaged.
 * What stands behind the end of the stream is ignored.
 */
titellus_status tij_brotli_read(tit_guard *guard, const uint8_t *data, size_t size, size_t most, uint8_t **out,
                                size_t *out_size);

#endif
