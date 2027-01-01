#ifndef TITELLUS_JPEG_H
#define TITELLUS_JPEG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Turns JPEG files into JPEG XL files that lose nothing: every viewer of JPEG XL shows them, and the very same JPEG
 * file can be made from them again. They are about a fifth smaller, but pictures of a few dozen pixels a side can grow.
 * It is a library beside titellus, which it needs in the same version.
 *
 * Unless a comment says otherwise, pointers are not null and are used only during the call that they are passed to. A
 * function that fails leaves its results as they were. There is no global state: any number of threads may use the
 * library at once, each with its own arguments.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum titellus_jpeg_status {
    TITELLUS_JPEG_OK = 0,
    TITELLUS_JPEG_NO_MEMORY,
    TITELLUS_JPEG_TOO_LARGE, /* more than the usual readers, or a limit of the caller, allow */
    TITELLUS_JPEG_CANCELLED,
    TITELLUS_JPEG_NOT_JPEG, /* what was to be written is no JPEG file */
    TITELLUS_JPEG_NOT_JXL, /* what was to be restored is no JPEG XL file */
    TITELLUS_JPEG_NO_ORIGINAL, /* a JPEG XL file that was not made from a JPEG file, or does not say how */
    TITELLUS_JPEG_CUT_OFF, /* the file ends too early */
    TITELLUS_JPEG_DAMAGED, /* the file breaks the rules of its format */
    TITELLUS_JPEG_UNSUPPORTED, /* a kind of file that JPEG XL has no place for, or that this library does not know */
    TITELLUS_JPEG_NOT_EXACT, /* the very same JPEG file could not be made again, so nothing was written */
} titellus_jpeg_status;

/* A short English sentence. */
const char *titellus_jpeg_status_text(titellus_jpeg_status status);

/* Null takes the usual ones, which are those of a structure full of zeros. */
typedef struct titellus_jpeg_options {
    uint32_t threads; /* at most this many, with the calling one; 0 chooses by the size of the picture */
    bool (*cancelled)(void *context); /* or null; asked now and then, by any thread */
    void *cancel_context;
    /*
     * The most bytes that what is read from a file may take. 0 stands for 256 MiB and 64 bytes for each pixel. What
     * making a JPEG XL file takes comes on top, up to about 30 bytes for each pixel and a few MiB for each thread. A
     * file of a few KiB can hold a blank picture of 65,535 by 65,535 pixels, so set this for files from strangers.
     */
    size_t memory;
    /* Writing ends with making the JPEG again and comparing it. This leaves that out, for half the time. */
    bool skip_check;
} titellus_jpeg_options;

/*
 * Makes a JPEG XL file from a complete JPEG file, in memory that titellus_jpeg_free releases. JPEG files with one or
 * three components of 8 bits can be taken, baseline or progressive, with sampling factors of 1 and 2, of which the
 * first component has the largest, and of 1 alone when they hold RGB. Those with arithmetic codes, four components or
 * restart intervals that change from scan to scan are refused, and so is damage that leaves in doubt what the picture
 * is. Bytes between segments that belong to nothing are kept.
 */
titellus_jpeg_status titellus_jpeg_write(const uint8_t *jpeg, size_t size, const titellus_jpeg_options *options,
                                         uint8_t **file, size_t *file_size);

/*
 * Makes the JPEG file again, byte for byte, that a JPEG XL file was made from by this library or by another one, in
 * memory that titellus_jpeg_free releases.
 */
titellus_jpeg_status titellus_jpeg_restore(const uint8_t *file, size_t size, const titellus_jpeg_options *options,
                                           uint8_t **jpeg, size_t *jpeg_size);

/* Releases memory that this library returned; null is allowed. */
void titellus_jpeg_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
