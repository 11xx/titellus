#ifndef BENCH_BOXES_H
#define BENCH_BOXES_H

#include <stddef.h>
#include <stdint.h>

/*
 * Checks the boxes of a JPEG XL file: that they fill the file to its last byte, and that they hold one codestream,
 * whole and in order. What the codestream says is left to the decoders. Returns NULL for a right file, and for one
 * that is a bare codestream, and otherwise what is wrong.
 */
const char *bench_boxes_check(const uint8_t *data, size_t size);

#endif
