#ifndef TITELLUS_H
#define TITELLUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * titellus writes and reads lossless JPEG XL pictures of 8 bits a channel.
 *
 * Pointers are never null unless a comment says so, and are used only during the call that they are passed to. A
 * function that fails leaves its results as they were. There is no global state: any number of threads may use the
 * library at once, each with its own arguments. Pixels are sRGB, their alpha is not multiplied in, and rows go from top
 * to bottom, each one stride bytes behind the one before.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum titellus_status {
    TITELLUS_OK = 0,
    TITELLUS_NO_MEMORY,
    TITELLUS_BAD_ARGUMENT,
    TITELLUS_TOO_LARGE, /* a side or an area beyond what the format, or a limit of the caller, allows */
    TITELLUS_SOURCE_FAILED, /* a function that gives rows returned false */
    TITELLUS_SINK_FAILED, /* a function that takes bytes returned false */
    TITELLUS_CANCELLED,
    TITELLUS_NOT_JXL,
    TITELLUS_CUT_OFF, /* the file ends too early */
    TITELLUS_DAMAGED, /* the file breaks the rules of the format */
    TITELLUS_UNSUPPORTED, /* a sound file, as far as is known, that uses what this library does not read */
} titellus_status;

/* A short English sentence. */
const char *titellus_status_text(titellus_status status);

/* The bytes of a pixel in the order in which they stand in memory. The byte X is ignored, or written as 255. */
typedef enum titellus_layout {
    TITELLUS_RGB = 0,
    TITELLUS_RGBA,
    TITELLUS_RGBX,
    TITELLUS_BGRA,
    TITELLUS_BGRX,
} titellus_layout;

typedef struct titellus_picture {
    const uint8_t *pixels;
    size_t stride;
    uint32_t width;
    uint32_t height;
    titellus_layout layout;
} titellus_picture;

/* Rows asked for once, from top to bottom, by one thread at a time but not always the same one. */
typedef struct titellus_rows {
    bool (*read)(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride);
    void *context;
    uint32_t width;
    uint32_t height;
    titellus_layout layout;
} titellus_rows;

/* Takes a file in pieces, one behind the other. */
typedef struct titellus_sink {
    bool (*write)(void *context, const uint8_t *data, size_t size);
    void *context;
} titellus_sink;

typedef struct titellus_options {
    uint32_t threads; /* at most this many, with the calling one; 0 chooses by the size of the picture */
    bool (*cancelled)(void *context); /* or null; asked now and then, by any thread */
    void *cancel_context;
} titellus_options;

/* Writes a complete file to memory that titellus_free releases. options may be null. */
titellus_status titellus_write(const titellus_picture *picture, const titellus_options *options, uint8_t **file,
                               size_t *size);

/* The same from rows that need not be in memory together, to a sink. */
titellus_status titellus_write_rows(const titellus_rows *rows, const titellus_options *options,
                                    const titellus_sink *sink);

/* Releases memory that this library returned; null is allowed. */
void titellus_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
