#ifndef TIJ_BROTLI_WRITE_H
#define TIJ_BROTLI_WRITE_H

#include "entropy.h"

/* Appends a Brotli stream (RFC 7932) with these bytes to whole bytes of an output. False when memory runs out. */
bool tij_brotli_write(const uint8_t *data, size_t size, tit_bits *out);

#endif
