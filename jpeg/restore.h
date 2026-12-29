#ifndef TIJ_RESTORE_H
#define TIJ_RESTORE_H

#include "jpeg_build.h"
#include "titellus-jpeg.h"

/* Makes the JPEG file again that a JPEG XL file was made from, piece by piece. */
titellus_jpeg_status tij_restore(const uint8_t *file, size_t size, const titellus_jpeg_options *options,
                                 const tij_sink *sink);

#endif
