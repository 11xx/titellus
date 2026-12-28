#ifndef TIT_READ_CONTAINER_H
#define TIT_READ_CONTAINER_H

#include "read_guard.h"

/* The codestream of a file, which is all of it, or stands in one or more boxes. */
typedef struct tit_codestream {
    const uint8_t *data;
    size_t size;
    uint8_t *joined; /* memory of our own, when it stood in parts */
    titellus_status rest; /* what is wrong with the file behind the start of the codestream */
} tit_codestream;

/* Finds the codestream as far as the file is sound. So a header can be read from the first bytes of a file. */
titellus_status tit_codestream_open(tit_guard *guard, const uint8_t *file, size_t size, tit_codestream *stream);
void tit_codestream_close(tit_guard *guard, tit_codestream *stream);

#endif
