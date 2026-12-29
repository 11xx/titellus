#ifndef TIJ_JPEG_BUILD_H
#define TIJ_JPEG_BUILD_H

#include "jpeg_data.h"

/* Takes the bytes of a file in pieces; false ends the work. */
typedef struct tij_sink {
    bool (*take)(void *context, const uint8_t *data, size_t size);
    void *context;
} tij_sink;

/*
 * Makes the file again that the parts were taken from. Parts that fit no file are TITELLUS_DAMAGED, and a sink that has
 * enough is TITELLUS_SINK_FAILED.
 */
titellus_status tij_jpeg_build(tit_guard *guard, const tij_jpeg *jpeg, const tij_sink *sink);

#endif
