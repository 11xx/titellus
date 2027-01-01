#ifndef TIT_PHOTO_ROWS_H
#define TIT_PHOTO_ROWS_H

#include "photo.h"

/*
 * Turns the pixels of a group into the numbers that are coded. Every pixel gets two of them, one for each way to
 * predict it, and a cell, which says what is known about its surroundings.
 */
enum {
    TIT_PHOTO_CHANNELS = 4,
    TIT_PHOTO_STRIP = 8, /* rows done at once */
    TIT_PHOTO_PADDING = 32, /* numbers before and behind a row that may be read, and written with anything */

    TIT_ERROR_LEVELS = 14, /* of the weighted predictor's largest error nearby */
    TIT_BEFORE_LEVELS = 6, /* of the gradient's error in the channel before */
    TIT_SLOPE_LEVELS = 6, /* of the larger of two slopes */
    TIT_CHANNEL_CELLS = TIT_ERROR_LEVELS * TIT_BEFORE_LEVELS * TIT_SLOPE_LEVELS,
    /* Where nothing is weighed, slopes tell the most, and there are fewer cells: */
    TIT_MISS_LEVELS = 4, /* of how far the last sample is from the plane through its neighbours */
    TIT_STEEP_LEVELS = 11, /* of the largest of four slopes */
    TIT_MOST_SLOPE_LEVELS = TIT_STEEP_LEVELS,
    TIT_PHOTO_CELLS = TIT_PHOTO_CHANNELS * TIT_CHANNEL_CELLS,
};

/* Whether the cells of a channel tell the errors of the one before. Those of the first and of alpha do not. */
static inline bool tit_has_before(uint32_t channel) {
    return channel == 1U || channel == 2U;
}

/* The cells of a channel go by errors, then by the channel before and then by slopes, which have so many levels. */
static inline uint32_t tit_slope_levels(bool is_light) {
    return is_light ? TIT_STEEP_LEVELS : TIT_SLOPE_LEVELS;
}

/* A number is on the level that says how many of these it is greater than. */
extern const int16_t tit_error_limits[TIT_ERROR_LEVELS - 1];
extern const int16_t tit_before_limits[TIT_BEFORE_LEVELS - 1];
extern const int16_t tit_slope_limits[TIT_SLOPE_LEVELS - 1];
extern const int16_t tit_miss_limits[TIT_MISS_LEVELS - 1]; /* where nothing is weighed, as the next ones */
extern const int16_t tit_steep_limits[TIT_STEEP_LEVELS - 1];

/* The constants of the weighted predictor, by their places in the header of a group. */
typedef struct tit_weighting {
    uint8_t error[2];
    uint8_t third[5];
    uint8_t weight[4];
} tit_weighting;

/*
 * Found by a search over many photographs, among those that take shifts instead of multiplications. For samples of up
 * to 510 they keep every error below 2^15 eighths: the guesses miss by at most 4 samples and 3/8 of the errors nearby.
 */
static const tit_weighting tit_photo_weighting = {
    .error = {4U, 4U},
    .third = {4U, 4U, 4U, 8U, 20U},
    .weight = {8U, 8U, 8U, 8U},
};

/* The colour transforms in use, by the numbers of the format. */
typedef enum tit_transform {
    TIT_TRANSFORM_LUMA = 13, /* two halvings: of green and red, then of that and blue */
    TIT_TRANSFORM_GREEN = 31, /* green, then red and blue less green */
} tit_transform;

typedef enum tit_guess {
    TIT_GUESS_WEIGHTED = 0,
    TIT_GUESS_GRADIENT,
} tit_guess;

enum {
    TIT_GUESSES = TIT_GUESS_GRADIENT + 1,
};

typedef struct tit_photo_group {
    const tit_pixels *pixels;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
    tit_transform transform;
} tit_photo_group;

/*
 * Which groups to sample, which of their rows, and how many for a group that is not as high as the highest. All lie
 * without order: at even distances they could all miss what repeats in a picture.
 */
uint32_t tit_photo_sampled_group(uint32_t sample, uint32_t samples, uint32_t groups);
uint32_t tit_photo_sampled_row(uint32_t sample, uint32_t i, uint32_t rows, uint32_t height);
uint32_t tit_photo_sampled_rows(uint32_t rows, uint32_t height, uint32_t highest);

/* One of the groups of a picture, without a transform. */
tit_photo_group tit_photo_group_at(const tit_pixels *pixels, uint32_t channels, uint32_t group_dim, uint32_t index);

/* The rows at work, for one thread. Rows are stride numbers apart and each begins behind its padding. */
typedef struct tit_strip {
    size_t stride;
    bool is_sparse; /* long stretches of 0 are worth looking for */
    bool is_light[TIT_PHOTO_CHANNELS]; /* nothing is weighed: the mean stands in, and errors are misses */
    uint32_t first; /* the row of the group that comes first */
    uint32_t rows;
    int16_t *samples[TIT_PHOTO_CHANNELS]; /* two rows more, above the first */
    int16_t *errors[TIT_PHOTO_CHANNELS]; /* of the weighted guess in eighths; one row more, above the first */
    uint16_t
        *parts[TIT_PHOTO_CHANNELS]; /* errors of the four guesses that it weighs, pixel by pixel, in the row above */
    uint32_t *numbers; /* what is coded, for the channel done last: a guess in each half, the first one lower */
    uint16_t *gradients; /* the numbers of the gradient once more, for the channel after this one */
    uint16_t *cells; /* numbered within the channel */
    void *memory;
    void *wide_memory;
} tit_strip;

bool tit_strip_open(tit_strip *strip, uint32_t widest, uint32_t channels);
void tit_strip_close(tit_strip *strip);

static inline uint32_t tit_number(uint32_t numbers, tit_guess guess) {
    return numbers >> (16U * (uint32_t)guess) & 0xFFFFU;
}

/* Reads a row of a group and transforms it. May write as many numbers behind it as padding allows. */
void tit_photo_load_row(const tit_photo_group *group, uint32_t y, int16_t *const rows[TIT_PHOTO_CHANNELS], bool plain);

/* Chooses the transform that suits a group by about so many of its rows. Needs room for two rows of each channel. */
tit_transform tit_photo_choose_transform(const tit_photo_group *group, uint32_t sampled_rows,
                                         int16_t *const above[TIT_PHOTO_CHANNELS],
                                         int16_t *const rows[TIT_PHOTO_CHANNELS], bool plain);

/* Goes on to the next rows of a group, or to its first ones, and reads them. False behind the last row. */
void tit_strip_begin(tit_strip *strip);
bool tit_strip_next(tit_strip *strip, const tit_photo_group *group, bool plain);

/* Fills in numbers and cells for one channel. All channels before it must have been done for the same rows. */
void tit_strip_predict(tit_strip *strip, const tit_photo_group *group, uint32_t channel, bool plain);

#endif
