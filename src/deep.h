#ifndef TIT_DEEP_H
#define TIT_DEEP_H

#include "colours.h"
#include "pool.h"
#include "rows.h"
#include "titellus.h"

/*
 * Pictures whose pixels are not three or four bytes: of more than 8 bits a channel, or grey. What a page repeats is
 * looked for in a stand-in, a picture of four bytes a pixel in which each colour has another in its place that looks
 * much like it, and that no other colour has. What is written are the samples that these stand for.
 *
 * Marks differ from the ground by cells, as in cells.h. Here each cell stands for one difference between the samples,
 * so that a letter that differs from its ground alike has the same cells wherever it is.
 */
enum {
    TIT_DEEP_CHANNELS = 4, /* red, green, blue and alpha; those of grey are alike */
};

/* 64-bit values that are numbered as they come. */
typedef struct tit_wide_set {
    uint64_t *values;
    uint32_t *slots; /* one more than a number; 0 when free */
    uint32_t bits;
    uint32_t count;
} tit_wide_set;

/* What stands for what: the value and its name have the same number. */
typedef struct tit_names {
    tit_wide_set values;
    tit_colours names;
} tit_names;

typedef struct tit_deep {
    const uint8_t *pixels; /* of the caller */
    size_t stride;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_bytes;
    bool is_wide; /* samples have 16 bits */
    uint8_t places[TIT_DEEP_CHANNELS]; /* where the sample of each channel stands in a pixel, counted in samples */
    bool is_grey;
    bool has_alpha;
    int32_t most; /* the largest sample */

    uint32_t *stand_in; /* row by row; red lowest, and alpha on top */
    bool is_opaque;
    int32_t scale; /* samples are so many times what stands for them, or 0 when they have to be looked up */
    tit_names colours;
    tit_names cells;
    tit_wide_set pairs; /* of a colour and its ground, */
    uint32_t *cell_of_pair; /* and the cell for each */
    size_t pair_room;
    uint16_t alphas[256]; /* what each alpha of the stand-in stands for */
} tit_deep;

/*
 * Makes a stand-in that is only rounded, which is enough to tell photographs. is_sound becomes false when a sample is
 * larger than the bits allow. These return false when memory runs out.
 */
bool tit_deep_open(tit_deep *deep, tit_pool *pool, const titellus_picture *picture, uint32_t bits, bool *is_sound);

/* Gives each colour one of its own. When there are too many for that, fits becomes false. */
bool tit_deep_name_colours(tit_deep *deep, tit_pool *pool, bool *fits);

/* Names what the marks of all bands differ by from their ground. */
bool tit_deep_name_cells(tit_deep *deep, tit_pool *pool, const tit_band *bands, uint32_t band_count, bool *fits);

/* The cell for a colour on a ground, which has been named. */
uint32_t tit_deep_cell(const tit_deep *deep, uint32_t colour, uint32_t ground);

/* The same for one that may be new. Only one thread may do this, and none other use the names meanwhile. */
bool tit_deep_add_cell(tit_deep *deep, uint32_t colour, uint32_t ground, uint32_t *cell);

/* The samples of a colour of the stand-in, and those of a cell, whose alpha is 0. */
void tit_deep_colour_samples(const tit_deep *deep, uint32_t colour, int32_t samples[TIT_DEEP_CHANNELS]);
void tit_deep_cell_samples(const tit_deep *deep, uint32_t cell, int32_t samples[TIT_DEEP_CHANNELS]);

/* A cell that stands for a colour itself, as on sheets where such colours and differences lie side by side. */
#define TIT_COLOUR_CELL (UINT32_C(1) << 31)

/* The samples of the caller's pixels: a row for each channel, or null for one that does not matter. */
void tit_deep_load(const tit_deep *deep, uint32_t x, uint32_t y, uint32_t count,
                   int32_t *const rows[TIT_DEEP_CHANNELS]);

/* What was found out about samples, behind what it takes to round them. */
typedef struct tit_sample_notes {
    uint32_t factor; /* turns a sample into its byte, shifted up */
    int32_t scale; /* turns a byte into the sample that it stands for exactly, or 0 */
    int32_t largest;
    int32_t least_alpha;
    int32_t uneven; /* not 0 when a sample is no multiple of its byte */
} tit_sample_notes;

tit_sample_notes tit_deep_start_notes(const tit_deep *deep);

/* Writes the pixels of a row in 8 bits a sample, or at least near to that where a sample is between two bytes. */
void tit_deep_round(const tit_deep *deep, uint32_t y, uint32_t *to, tit_sample_notes *notes);

#endif
