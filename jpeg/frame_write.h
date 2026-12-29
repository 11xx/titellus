#ifndef TIJ_FRAME_WRITE_H
#define TIJ_FRAME_WRITE_H

#include "frame.h"
#include "pool.h"
#include "vardct.h"

/* What a picture says of itself beside its samples. */
typedef struct tij_about {
    tij_bytes profile; /* of its colours, or empty for sRGB */
    uint32_t orientation; /* 1 to 8, as Exif numbers them */
} tij_about;

/*
 * Appends the parts of a codestream with the coefficients of a JPEG, which are changed on the way. The memory of the
 * parts belongs to the heap of the pool. A failure is TITELLUS_NO_MEMORY, also when the pool was stopped,
 * TITELLUS_TOO_LARGE, or TITELLUS_UNSUPPORTED.
 */
titellus_status tij_frame_write(tit_pool *pool, tij_jpeg *jpeg, const tij_about *about, tit_file *file);

#endif
