#ifndef TIT_DEFLATE_H
#define TIT_DEFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A raw deflate encoder for filtered picture rows. Each call codes one piece of a stream and ends it on a byte
 * boundary without reference to earlier pieces, so pieces coded on different threads join by concatenation.
 */
enum {
    TIT_DEFLATE_MAX_INPUT = 1 << 24,
};

typedef struct tit_deflate tit_deflate;

/* An encoder lives in memory of this size that the caller provides and frees. */
size_t tit_deflate_size(void);
tit_deflate *tit_deflate_init(void *memory);

/* Room that tit_deflate_encode needs for len bytes of input. */
size_t tit_deflate_bound(size_t len);

/* pixel and stride are the distances to the previous pixel and the row above. Returns the bytes written. */
size_t tit_deflate_encode(tit_deflate *d, const uint8_t *data, size_t len, size_t pixel, size_t stride, bool last,
                          uint8_t *out);

uint32_t tit_adler32(uint32_t adler, const uint8_t *data, size_t len);
/* The checksum of two joined pieces from their separate checksums; len is the length of the second. */
uint32_t tit_adler32_join(uint32_t first, uint32_t second, uint64_t len);

#endif
