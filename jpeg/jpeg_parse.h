#ifndef TIJ_JPEG_PARSE_H
#define TIJ_JPEG_PARSE_H

#include "jpeg_data.h"

/*
 * Takes a JPEG file apart. Its segments stay where they are in the file. JPEG files that break the rules are
 * TITELLUS_DAMAGED or TITELLUS_CUT_OFF, those of a kind that JPEG XL has no place for are TITELLUS_UNSUPPORTED, and
 * what does not even begin like a JPEG is TITELLUS_NOT_JXL. Closing the parts is up to the caller,
 * also after a failure.
 */
titellus_status tij_jpeg_parse(tit_guard *guard, const uint8_t *data, size_t size, tij_jpeg *jpeg);

/* Looks for the size of the picture, which stays as it was when there is none to be found. */
void tij_jpeg_find_size(const uint8_t *data, size_t size, uint32_t *width, uint32_t *height);

#endif
