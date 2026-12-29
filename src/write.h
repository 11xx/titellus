#ifndef TIT_WRITE_H
#define TIT_WRITE_H

#include "memory.h"
#include "titellus.h"

/*
 * titellus_write for callers that write many pictures. Its memory comes from a heap of theirs with as many workers as
 * threads may take part, which this thread has to have entered as the first one. The file itself is from malloc.
 */
titellus_status tit_write_from_heap(const titellus_picture *picture, const titellus_options *options, tit_heap *heap,
                                    uint8_t **file, size_t *size);

/* The threads that these options stand for with a picture of this size, at most. */
uint32_t tit_write_threads(const titellus_options *options, uint32_t width, uint32_t height);

#endif
