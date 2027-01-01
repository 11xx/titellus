#ifndef TIJ_JPEG_DATA_H
#define TIJ_JPEG_DATA_H

#include "read_guard.h"

/*
 * All that a JPEG file says, so that the very same bytes can be made from it again: its coefficients, and what its
 * maker was free to choose.
 */
enum {
    TIJ_COEFFICIENTS = 64, /* of a block */
    TIJ_COMPONENTS = 3,
    TIJ_QUANT_TABLES = 4,
    TIJ_CODE_LENGTHS = 16, /* the longest Huffman code */
    TIJ_HUFFMAN_SLOTS = 4, /* for tables of each of two classes */
    TIJ_MOST_MARKERS = 16384,
    TIJ_MOST_SCANS = 1024,
    TIJ_MOST_PADDING = (1 << 24) - 1, /* bits, if one of them is not set */
    TIJ_MOST_VALUE = 2047, /* of a coefficient */
    TIJ_MOST_QUANT = 32767,
};

/* Markers, by their second byte. */
enum {
    TIJ_FRAME_BASELINE = 0xC0,
    TIJ_FRAME_EXTENDED = 0xC1,
    TIJ_FRAME_PROGRESSIVE = 0xC2,
    TIJ_HUFFMAN = 0xC4,
    TIJ_RESTART = 0xD0, /* the first of eight */
    TIJ_START = 0xD8,
    TIJ_END = 0xD9,
    TIJ_SCAN = 0xDA,
    TIJ_QUANT = 0xDB,
    TIJ_INTERVAL = 0xDD,
    TIJ_APP = 0xE0, /* the first of sixteen */
    TIJ_COMMENT = 0xFE,
    TIJ_BETWEEN = 0xFF, /* no marker: stands for bytes between markers that belong to none */
};

/* Bytes that somebody else owns. */
typedef struct tij_bytes {
    const uint8_t *data;
    size_t size;
} tij_bytes;

/* Where the bytes of an APP segment are kept. The numbers are those of the format. */
typedef enum tij_app_kind {
    TIJ_APP_PLAIN = 0,
    TIJ_APP_PROFILE = 1,
    TIJ_APP_EXIF = 2,
    TIJ_APP_XMP = 3,
} tij_app_kind;

/* A segment from its marker's second byte on. */
typedef struct tij_segment {
    tij_bytes bytes;
    tij_app_kind kind;
} tij_segment;

typedef struct tij_quant {
    uint16_t values[TIJ_COEFFICIENTS]; /* in zigzag order, as in the file */
    uint8_t precision; /* 0 for bytes, 1 for two of them */
    uint8_t slot;
    bool is_last; /* in its segment */
} tij_quant;

typedef struct tij_huffman {
    uint8_t is_ac;
    uint8_t slot;
    bool is_last; /* in its segment */
    uint16_t counts[TIJ_CODE_LENGTHS + 1]; /* codes of each length */
    uint8_t symbols[256];
} tij_huffman;

typedef struct tij_component {
    uint8_t id;
    uint8_t across; /* sampling factors */
    uint8_t down;
    uint8_t quant; /* its table in the list */
    uint32_t columns; /* of blocks, with those that only fill up the last ones of the scan */
    uint32_t rows;
    int16_t *blocks; /* 64 coefficients each in zigzag order */
} tij_component;

typedef struct tij_scan_part {
    uint8_t component;
    uint8_t dc_slot;
    uint8_t ac_slot;
} tij_scan_part;

/* A block of a scan that ends with this many runs of 16 zeros that say nothing. */
typedef struct tij_idle_runs {
    uint32_t block;
    uint32_t count;
} tij_idle_runs;

typedef struct tij_scan {
    uint8_t count;
    tij_scan_part parts[TIJ_COMPONENTS];
    uint8_t first; /* coefficient */
    uint8_t last;
    uint8_t high; /* the bit that the scan before ended with, or 0 */
    uint8_t low; /* the bit that this one ends with */
    uint32_t *breaks; /* blocks where a run of empty ones ends that could have gone on */
    uint32_t break_count;
    uint32_t break_room;
    tij_idle_runs *idle;
    uint32_t idle_count;
    uint32_t idle_room;
} tij_scan;

/* An array of one kind that grows while it is filled. */
typedef struct tij_segments {
    tij_segment *items;
    uint32_t count;
    uint32_t room;
} tij_segments;

typedef struct tij_jpeg {
    uint32_t width;
    uint32_t height;
    uint32_t component_count;
    tij_component components[TIJ_COMPONENTS];
    uint32_t quant_count;
    tij_quant quants[TIJ_QUANT_TABLES];
    tij_huffman *huffman;
    uint32_t huffman_count;
    uint32_t huffman_room;
    tij_scan *scans;
    uint32_t scan_count;
    uint32_t scan_room;
    uint8_t *markers; /* in their order, without the start, up to the end */
    uint32_t marker_count;
    uint32_t marker_room;
    tij_segments apps;
    tij_segments comments;
    tij_segments between;
    tij_bytes tail; /* behind the end */
    uint32_t interval; /* MCUs between restarts, or 0 */
    uint8_t *padding; /* bits that fill up bytes, one in each; null when all are set, as they should be */
    uint32_t padding_count; /* or one more than the most, when there are more that are all set */
    uint32_t padding_room;
} tij_jpeg;

/* Makes room for one more item in one of these arrays; false when memory runs out. */
bool tij_grow(tit_guard *guard, void **items, uint32_t *room, uint32_t count, size_t size);

void tij_jpeg_close(tit_guard *guard, tij_jpeg *jpeg);

/* The rows and columns of blocks that a component has, and room for them, once the size and all factors are known. */
titellus_status tij_jpeg_open_blocks(tit_guard *guard, tij_jpeg *jpeg);

/* Largest sampling factors. */
uint32_t tij_most_across(const tij_jpeg *jpeg);
uint32_t tij_most_down(const tij_jpeg *jpeg);

/* Whether the three components are red, green and blue, by the rules that all readers of JPEG go by. */
bool tij_jpeg_is_rgb(const tij_jpeg *jpeg);

/* The blocks of a scan. With one component they are those that hold samples; with more they come in MCUs. */
typedef struct tij_scan_shape {
    uint32_t columns; /* of MCUs */
    uint32_t rows;
} tij_scan_shape;

tij_scan_shape tij_scan_shape_of(const tij_jpeg *jpeg, const tij_scan *scan);

/*
 * A scan of a few bytes can go over every block of a large picture, and a file can hold a thousand of them. So blocks
 * are counted as work: those of a scan, and how many all scans together may have. Real files stay far below.
 */
uint64_t tij_scan_blocks(const tij_jpeg *jpeg, const tij_scan *scan);
uint64_t tij_most_scan_blocks(const tij_jpeg *jpeg);

/* The work that reading the headers and codes of a JPEG XL file of this size may take, in samples. */
static inline uint64_t tij_work_for_bytes(size_t size) {
    enum { LEAST = 1 << 24, PER_BYTE = 1024 };
    return LEAST + (uint64_t)size * PER_BYTE;
}

static inline uint32_t tij_divide_up(uint32_t v, uint32_t by) {
    return v / by + ((v % by != 0U) ? 1U : 0U);
}

/* Row and column of a place in zigzag order: 8 * row + column. */
extern const uint8_t tij_zigzag[TIJ_COEFFICIENTS];

#endif
