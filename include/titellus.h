#ifndef TITELLUS_H
#define TITELLUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * titellus writes and reads lossless JPEG XL pictures of up to 16 bits a channel.
 *
 * Unless a comment says otherwise, pointers are not null and are used only during the call that they are passed to. A
 * context can be anything, and goes to the functions beside it. A function that fails leaves its results as they were,
 * all but the pixels of a picture that it was reading. There is no global state: any number of threads may use the
 * library at once, each with its own arguments, and so may the functions that it calls. Rows go from top to bottom,
 * each one stride bytes behind the one before. A stride is at least the bytes of the pixels in a row. No colour is
 * ever converted: a file says what the colours are, and its samples stay as they were.
 */
#ifdef __cplusplus
extern "C" {
#endif

typedef enum titellus_status {
    TITELLUS_OK = 0,
    TITELLUS_NO_MEMORY,
    TITELLUS_BAD_ARGUMENT,
    TITELLUS_TOO_LARGE, /* more than the format, the usual readers of it, or a limit of the caller allow */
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

/*
 * The samples of a pixel in the order in which they stand in memory. The byte X is ignored, or written as 255. Samples
 * have 8 bits, or 16 where the name ends so: these are in the byte order of the machine, at any address.
 */
typedef enum titellus_layout {
    TITELLUS_RGB = 0,
    TITELLUS_RGBA,
    TITELLUS_RGBX,
    TITELLUS_BGRA,
    TITELLUS_BGRX,
    TITELLUS_BGR,
    TITELLUS_GREY,
    TITELLUS_GREY_ALPHA,
    TITELLUS_RGB16,
    TITELLUS_RGBA16,
    TITELLUS_BGRA16,
    TITELLUS_GREY16,
    TITELLUS_GREY_ALPHA16,
} titellus_layout;

/*
 * What colours mean, by the numbers for primaries and transfer of ITU-T H.273, as in the chunk cICP of a PNG: 1 and 13
 * are sRGB, 12 and 13 Display P3, 9 and 16 or 18 BT.2020 with PQ or HLG, and a transfer of 8 is linear. The white point
 * comes with the primaries. An ICC profile takes the place of both, and is kept to the byte.
 */
typedef struct titellus_colour {
    uint8_t primaries; /* 1, 4 to 9, 11, 12 or 22 */
    uint8_t transfer; /* 1, 4, 5, 6, 8, 13 to 18 */
    const uint8_t *profile; /* or null; for RGB, or for grey with a layout of grey */
    size_t profile_size;
} titellus_colour;

typedef struct titellus_picture {
    const uint8_t *pixels;
    size_t stride;
    uint32_t width;
    uint32_t height;
    titellus_layout layout;
    /* The rest may be zero. */
    uint32_t bits; /* that samples of 16 bits use, 8 to 16 from the lowest up; 0 for all */
    bool is_multiplied; /* the colours have been multiplied by alpha, which the file will say */
    const titellus_colour *colour; /* null is sRGB */
} titellus_picture;

/* Rows asked for once, from top to bottom, by one thread at a time but not always the same one. */
typedef struct titellus_rows {
    bool (*read)(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride);
    void *context;
    uint32_t width;
    uint32_t height;
    titellus_layout layout;
    uint32_t bits; /* these as in a picture */
    bool is_multiplied;
    const titellus_colour *colour;
} titellus_rows;

/* Takes a file in pieces, one behind the other. */
typedef struct titellus_sink {
    bool (*write)(void *context, const uint8_t *data, size_t size);
    void *context;
} titellus_sink;

/*
 * Memory that a program which writes many pictures keeps from one to the next, so that the system need not find and
 * clear it each time. It holds about what the largest of them took, until it is closed. One call at a time may use it.
 */
typedef struct titellus_store titellus_store;

titellus_status titellus_store_open(titellus_store **store);

/* Null is allowed. Files that were written with it stay as they are. */
void titellus_store_close(titellus_store *store);

/* Null takes the usual ones, which are those of a structure full of zeros. */
typedef struct titellus_options {
    uint32_t threads; /* at most this many, with the calling one; 0 chooses by the size of the picture */
    bool (*cancelled)(void *context); /* or null; asked now and then, by any thread */
    void *cancel_context;
    /*
     * Most bytes that reading may take beside file, pixels and threads. 0 stands for 256 MiB, 64 bytes for each pixel
     * and the size of the file, with rows counted as a multiple of 16 pixels wide. Below that one thread draws pages,
     * so that a limit is enough every time or never.
     *
     * For writing it is what a long page of 8 bits may take, about, whatever its height. 0 stands for 256 MiB, or up to
     * twice that where a page is full of maps and photographs. Each thread needs some hundred rows, and has them also
     * where that is more. Less memory makes such a page fall into more frames, and so changes the file, which the
     * number of threads never does. Grey pictures and those of 16 bits are held whole, whatever the limit.
     */
    size_t memory;
    bool may_round; /* deeper files can be read into samples of 8 bits, which are rounded */
    titellus_store *store; /* or null; for writing still pictures, all but the long pages that memory speaks of */
} titellus_options;

/* Writes a complete file to memory that titellus_free releases. */
titellus_status titellus_write(const titellus_picture *picture, const titellus_options *options, uint8_t **file,
                               size_t *size);

/*
 * The same file from rows that a function gives, and to a sink, which is always called by the calling thread. Rows are
 * forgotten as soon as what they hold is known, but for those of pictures up to 64 Mi pixels that memory allows for, of
 * grey pictures and of those of 16 bits, which are kept until the file is made. The sink gets a page of photographs in
 * parts, while there are rows to come; one of text is mostly gathered to its end.
 */
titellus_status titellus_write_rows(const titellus_rows *rows, const titellus_options *options,
                                    const titellus_sink *sink);

typedef struct titellus_info {
    uint32_t width;
    uint32_t height;
    bool has_alpha;
    bool has_other_colours; /* the file names a colour space beside sRGB, or carries a profile, whatever that holds */
    bool can_read; /* as far as the headers tell: false when one is wrong, or uses what this library does not read */
    uint32_t bits; /* 8, or 9 to 16 for a file that only layouts of 16 bits hold */
    bool is_grey;
    bool is_multiplied; /* the colours have been multiplied by alpha, and are given so */
    bool has_profile; /* which titellus_read_profile gives */
    uint8_t primaries; /* as in titellus_colour, or 2 when no number says it */
    uint8_t transfer;
} titellus_info;

/* Pixels of a picture, counted from its upper left corner. It lies inside of the picture and is not empty. */
typedef struct titellus_rectangle {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} titellus_rectangle;

/*
 * Looks at the headers of a file, of which the first part may do. Files that were not written losslessly with pixels
 * of 1, 2, 4 or 8 to 16 bits a channel can be left to another library; can_read tells most of them. Pixels are read as
 * they are stored: a caller that has_other_colours or is_multiplied matters to has to convert them, or to leave such
 * files to others as well. What can_read promises may still turn out wrong while the picture is read.
 */
titellus_status titellus_read_info(const uint8_t *file, size_t size, titellus_info *info);

/* Gives the ICC profile of a file in new memory that titellus_free releases, or null and 0 when it has none. */
titellus_status titellus_read_profile(const uint8_t *file, size_t size, uint8_t **profile, size_t *profile_size);

/*
 * Reads a whole picture into the caller's memory, with the size that titellus_read_info gives. Samples go from 0 to the
 * largest one of the bits that it tells: those of fewer bits than 8 are spread over 0 to 255. Grey fits all layouts, a
 * missing alpha is the largest sample, and alpha is left out of layouts without it. A layout of grey for a file with
 * colours, and one of 8 bits for a deeper file unless it may be rounded, are TITELLUS_UNSUPPORTED. The pixels are
 * exact, or undefined when reading fails. What no pixel needs, such as a layer that later ones cover whole, may be
 * broken without notice.
 */
titellus_status titellus_read(const uint8_t *file, size_t size, const titellus_options *options, titellus_layout layout,
                              uint8_t *pixels, size_t stride);

/*
 * The same into new memory that titellus_free releases, whose rows follow each other without gaps. For large pictures
 * it can be faster than memory from malloc, as the system may give it large pages. info may be null.
 */
titellus_status titellus_read_new(const uint8_t *file, size_t size, const titellus_options *options,
                                  titellus_layout layout, uint8_t **pixels, titellus_info *info);

/* Reads parts of a picture, and keeps what several of them need. One thread at a time may use it. */
typedef struct titellus_reader titellus_reader;

/* The file has to stay as it is until the reader is closed, and so has the context for cancelling. */
titellus_status titellus_reader_open(const uint8_t *file, size_t size, const titellus_options *options,
                                     titellus_reader **reader);

/*
 * Reads a rectangle inside the picture, for about the cost of the groups of pixels that it touches. As above, its
 * pixels are undefined when reading fails.
 */
titellus_status titellus_reader_read(titellus_reader *reader, titellus_rectangle rectangle, titellus_layout layout,
                                     uint8_t *pixels, size_t stride);

/* Null is allowed. */
void titellus_reader_close(titellus_reader *reader);

/* Releases memory that this library returned; null is allowed. */
void titellus_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
