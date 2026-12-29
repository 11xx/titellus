#ifndef TIJ_STATUS_H
#define TIJ_STATUS_H

#include "titellus-jpeg.h"
#include "titellus.h"

/* What to tell a caller about a failure in a file of a kind, of which not_of_kind says that it is none. */
titellus_jpeg_status tij_status_from(titellus_status status, titellus_jpeg_status not_of_kind);

/* The options that the main library knows too. */
titellus_options tij_usual_options(const titellus_jpeg_options *options);

/* How much memory may be taken for a picture of this size. */
size_t tij_memory_for(const titellus_jpeg_options *options, uint32_t width, uint32_t height);

/* How many threads to use for a picture of this size. */
uint32_t tij_threads_for(const titellus_jpeg_options *options, uint32_t width, uint32_t height);

#endif
