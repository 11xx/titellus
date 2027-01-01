#include "photo_rows.h"

#include <stdlib.h>

#include "memory.h"
#include "photo_lanes.h"

enum {
    ROWS_ABOVE = 2,
    PARTS = 4,
    RED = 0,
    GREEN = 1,
    BLUE = 2,
    ALPHA = 3,
    CELL_BITS = 9,
};

const int16_t tit_error_limits[TIT_ERROR_LEVELS - 1] = {0, 2, 4, 7, 11, 16, 23, 33, 47, 70, 110, 180, 300};
const int16_t tit_before_limits[TIT_BEFORE_LEVELS - 1] = {0, 1, 3, 7, 15};
const int16_t tit_slope_limits[TIT_SLOPE_LEVELS - 1] = {0, 2, 6, 15, 31};
const int16_t tit_miss_limits[TIT_MISS_LEVELS - 1] = {0, 5, 31};
const int16_t tit_steep_limits[TIT_STEEP_LEVELS - 1] = {0, 1, 2, 3, 5, 8, 11, 15, 31, 47};

/* A number below most, without order. */
static uint32_t scatter(uint32_t i, uint32_t most) {
    uint32_t v = (i + 1U) * 0x9E3779B1U;
    v = (v ^ v >> 15U) * 0x85EBCA77U;
    return (v ^ v >> 13U) % most;
}

uint32_t tit_photo_sampled_group(uint32_t sample, uint32_t samples, uint32_t groups) {
    const uint32_t start = (uint32_t)((uint64_t)sample * groups / samples);
    return start + scatter(sample, (uint32_t)((sample + 1ULL) * groups / samples) - start);
}

uint32_t tit_photo_sampled_row(uint32_t sample, uint32_t i, uint32_t rows, uint32_t height) {
    const uint32_t top = i * height / rows;
    return top + scatter(sample * rows + i, (i + 1U) * height / rows - top);
}

uint32_t tit_photo_sampled_rows(uint32_t rows, uint32_t height, uint32_t highest) {
    const uint32_t share = (uint32_t)(((uint64_t)rows * height + highest - 1U) / highest);
    return (share < height) ? share : height;
}

tit_photo_group tit_photo_group_at(const tit_pixels *pixels, uint32_t channels, uint32_t group_dim, uint32_t index) {
    const uint32_t columns = (pixels->width + group_dim - 1U) / group_dim;
    const uint32_t x = index % columns * group_dim;
    const uint32_t y = index / columns * group_dim;
    const uint32_t width = pixels->width - x;
    const uint32_t height = pixels->height - y;
    return (tit_photo_group){
        .pixels = pixels,
        .x = x,
        .y = y,
        .width = (width < group_dim) ? width : group_dim,
        .height = (height < group_dim) ? height : group_dim,
        .channels = channels,
    };
}

bool tit_strip_open(tit_strip *strip, uint32_t widest, uint32_t channels) {
    enum {
        CHANNEL_ROWS = ROWS_ABOVE + TIT_PHOTO_STRIP + 1 + TIT_PHOTO_STRIP + PARTS,
        SPARE_ROWS = ROWS_ABOVE + TIT_PHOTO_STRIP, /* for an alpha that is read and not used */
        SHARED_ROWS = 2 * TIT_PHOTO_STRIP,
    };
    const size_t stride = widest + 2U * (size_t)TIT_PHOTO_PADDING;
    int16_t *signed_rows =
        tit_new_zeroed(stride * ((size_t)channels * CHANNEL_ROWS + SPARE_ROWS + SHARED_ROWS), sizeof *signed_rows);
    uint32_t *wide_rows = tit_new_zeroed(stride * TIT_PHOTO_STRIP, sizeof *wide_rows);
    if (signed_rows == NULL || wide_rows == NULL) {
        tit_drop(signed_rows);
        tit_drop(wide_rows);
        return false;
    }
    *strip = (tit_strip){.stride = stride, .memory = signed_rows, .wide_memory = wide_rows};
    int16_t *at = signed_rows + TIT_PHOTO_PADDING;
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        strip->samples[c] = at;
        at += stride * (ROWS_ABOVE + TIT_PHOTO_STRIP);
        if (c >= channels) {
            break;
        }
        strip->errors[c] = at;
        at += stride * (1U + TIT_PHOTO_STRIP);
        strip->parts[c] = (uint16_t *)at + (PARTS - 1) * TIT_PHOTO_PADDING;
        at += stride * PARTS;
    }
    strip->gradients = (uint16_t *)at;
    at += stride * TIT_PHOTO_STRIP;
    strip->cells = (uint16_t *)at;
    strip->numbers = wide_rows + TIT_PHOTO_PADDING;
    return true;
}

void tit_strip_close(tit_strip *strip) {
    tit_drop(strip->memory);
    tit_drop(strip->wide_memory);
    *strip = (tit_strip){0};
}

static int32_t cell_channel(uint32_t cell, uint32_t channel) {
    const uint32_t v = cell >> (CELL_BITS * channel) & 511U;
    return (v < 256U) ? (int32_t)v : (int32_t)v - 512;
}

/* The four channels of a row before the transform. */
static void read_row(const tit_photo_group *g, uint32_t y, int16_t *const row[TIT_PHOTO_CHANNELS]) {
    const tit_pixels *p = g->pixels;
    if (p->cells != NULL) {
        const uint32_t *in = p->cells[g->y + y] + g->x;
        for (uint32_t x = 0; x < g->width; ++x) {
            row[RED][x] = (int16_t)cell_channel(in[x], RED);
            row[GREEN][x] = (int16_t)cell_channel(in[x], GREEN);
            row[BLUE][x] = (int16_t)cell_channel(in[x], BLUE);
            row[ALPHA][x] = 0;
        }
        return;
    }
    uint32_t in[TIT_MAX_GROUP_DIM];
    tit_load_pixels(p->view, g->x, g->y + y, g->width, in);
    for (uint32_t x = 0; x < g->width; ++x) {
        for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
            row[c][x] = (int16_t)(in[x] >> (8U * c) & 255U);
        }
    }
}

static void transform_row(tit_transform transform, uint32_t width, int16_t *const row[TIT_PHOTO_CHANNELS]) {
    int16_t *restrict first = row[0];
    int16_t *restrict second = row[1];
    int16_t *restrict third = row[2];
    if (transform == TIT_TRANSFORM_GREEN) {
        for (uint32_t x = 0; x < width; ++x) {
            const int16_t red = first[x];
            const int16_t green = second[x];
            first[x] = green;
            second[x] = (int16_t)(red - green);
            third[x] = (int16_t)(third[x] - green);
        }
    } else if (transform == TIT_TRANSFORM_LUMA) {
        for (uint32_t x = 0; x < width; ++x) {
            const int32_t orange = second[x] - first[x];
            const int32_t middle = first[x] + (orange >> 1);
            const int32_t blue = third[x] - middle;
            first[x] = (int16_t)(middle + (blue >> 1));
            second[x] = (int16_t)orange;
            third[x] = (int16_t)blue;
        }
    }
}

static int16_t *sample_row(const tit_strip *s, uint32_t channel, uint32_t row) {
    return s->samples[channel] + (ROWS_ABOVE + row) * s->stride;
}

void tit_photo_load_row(const tit_photo_group *g, uint32_t y, int16_t *const rows[TIT_PHOTO_CHANNELS], bool plain) {
    if (!plain) {
        tit_lanes_load(g, y, rows);
        return;
    }
    read_row(g, y, rows);
    transform_row(g->transform, g->width, rows);
}

void tit_strip_begin(tit_strip *s) {
    s->first = 0;
    s->rows = 0;
}

/* The first row stands alone, because most of its neighbours are missing. It then is its own row above, too. */
bool tit_strip_next(tit_strip *s, const tit_photo_group *g, bool plain) {
    const uint32_t done = s->rows;
    const size_t row_size = s->stride * sizeof(int16_t);
    s->first += done;
    if (s->first >= g->height) {
        return false;
    }
    const uint32_t left = g->height - s->first;
    s->rows = (done == 0U) ? 1U : (left < TIT_PHOTO_STRIP) ? left : TIT_PHOTO_STRIP;
    for (uint32_t c = 0; c < g->channels; ++c) {
        if (done == 0U) {
            memset(s->errors[c] - TIT_PHOTO_PADDING, 0, row_size);
            memset(s->parts[c] - (size_t)PARTS * TIT_PHOTO_PADDING, 0, row_size * PARTS);
            continue;
        }
        int16_t *above = s->samples[c] - TIT_PHOTO_PADDING;
        const int16_t *last = above + (ROWS_ABOVE + done - 1U) * s->stride;
        memcpy(above, (done == 1U) ? last : last - s->stride, row_size);
        memcpy(above + s->stride, last, row_size);
        int16_t *errors = s->errors[c] - TIT_PHOTO_PADDING;
        memcpy(errors, errors + done * s->stride, row_size);
    }
    for (uint32_t row = 0; row < s->rows; ++row) {
        int16_t *const rows[TIT_PHOTO_CHANNELS] = {
            sample_row(s, 0U, row),
            sample_row(s, 1U, row),
            sample_row(s, 2U, row),
            sample_row(s, 3U, row),
        };
        tit_photo_load_row(g, s->first + row, rows, plain);
        for (uint32_t c = 0; c < g->channels; ++c) {
            rows[c][g->width] = rows[c][g->width - 1U]; /* stands in for the sample up and to the right */
        }
    }
    return true;
}

static int32_t gradient(int32_t up, int32_t left, int32_t corner) {
    const int32_t low = (up < left) ? up : left;
    const int32_t high = (up < left) ? left : up;
    return (corner < low) ? high : (corner > high) ? low : up + left - corner;
}

static int32_t larger(int32_t a, int32_t b) {
    return (abs(a) < abs(b)) ? abs(b) : abs(a);
}

static uint32_t level_of(int32_t size, const int16_t *limits, uint32_t count) {
    uint32_t level = 0;
    while (level < count && size > limits[level]) {
        level += 1U;
    }
    return level;
}

/* Bits of a number, roughly and in quarters, which is enough to tell good from bad. */
static uint32_t rough_bits(int32_t difference) {
    const uint32_t v = (uint32_t)abs(difference) * 2U + 1U;
    const uint32_t n = 31U - (uint32_t)__builtin_clz(v);
    return n * 4U + ((v << 2U >> n) & 3U);
}

tit_transform tit_photo_choose_transform(const tit_photo_group *group, uint32_t sampled_rows,
                                         int16_t *const above[TIT_PHOTO_CHANNELS],
                                         int16_t *const rows[TIT_PHOTO_CHANNELS], bool plain) {
    static const tit_transform choices[] = {TIT_TRANSFORM_GREEN, TIT_TRANSFORM_LUMA};
    tit_transform best = choices[0];
    uint64_t least = UINT64_MAX;
    const uint32_t step = 1U + group->height / sampled_rows;
    for (uint32_t i = 0; i < sizeof choices / sizeof *choices; ++i) {
        tit_photo_group g = *group;
        g.transform = choices[i];
        uint64_t bits = 0;
        for (uint32_t y = step / 2U + 1U; y < g.height; y += step) {
            tit_photo_load_row(&g, y - 1U, above, plain);
            tit_photo_load_row(&g, y, rows, plain);
            for (uint32_t c = 0; c < 3U; ++c) {
                const int16_t *up = above[c];
                const int16_t *row = rows[c];
                uint32_t x = 1;
                if (!plain) {
                    bits += tit_lanes_rough_bits(row, up, &x, g.width);
                }
                for (; x < g.width; ++x) {
                    bits += rough_bits(row[x] - gradient(up[x], row[x - 1U], up[x - 1U]));
                }
            }
        }
        if (bits < least) {
            least = bits;
            best = choices[i];
        }
    }
    return best;
}

/* A weight falls with the errors of its guess. The format prescribes every rounding. */
static uint32_t weight_of(uint32_t errors, uint32_t most) {
    const uint32_t size = 31U - (uint32_t)__builtin_clz(errors + 1U);
    const uint32_t shift = (size > 5U) ? size - 5U : 0U;
    return 4U + (most * ((UINT32_C(1) << 24U) / ((errors >> shift) + 1U)) >> shift);
}

static int32_t weigh(const int32_t guesses[PARTS], const uint32_t errors[PARTS]) {
    uint32_t weights[PARTS];
    uint32_t sum = 0;
    for (uint32_t i = 0; i < PARTS; ++i) {
        weights[i] = weight_of(errors[i], tit_photo_weighting.weight[i]);
        sum += weights[i];
    }
    const uint32_t shift = 27U - (uint32_t)__builtin_clz(sum);
    sum = 0;
    for (uint32_t i = 0; i < PARTS; ++i) {
        weights[i] >>= shift;
        sum += weights[i];
    }
    int64_t total = (int64_t)(sum >> 1U) - 1;
    for (uint32_t i = 0; i < PARTS; ++i) {
        total += (int64_t)guesses[i] * weights[i];
    }
    return (int32_t)(total * ((1 << 24) / (int32_t)sum) >> 24);
}

/* The errors of the weighted predictor for one row, and of its parts, which replace those of the row above. */
static void weigh_row(tit_strip *s, uint32_t channel, uint32_t row, uint32_t width) {
    const tit_weighting k = tit_photo_weighting;
    const uint32_t y = s->first + row;
    const int16_t *at = sample_row(s, channel, row);
    const int16_t *up = at - s->stride;
    const int16_t *above = up - s->stride;
    int16_t *errors = s->errors[channel] + (1U + row) * s->stride;
    const int16_t *errors_up = errors - s->stride;
    uint16_t *parts = s->parts[channel];
    uint32_t part_left[PARTS] = {0}; /* of the pixel to the left, and the one before it */
    uint32_t part_outer[PARTS] = {0};
    uint32_t part_corner[PARTS] = {0};
    for (uint32_t i = 0; i < PARTS; ++i) {
        part_corner[i] = parts[i];
    }
    for (uint32_t x = 0; x < width; ++x) {
        const int32_t left = (x > 0U) ? at[x - 1U] : (y > 0U) ? up[0] : 0;
        const int32_t n = ((y > 0U) ? up[x] : left) * 8;
        const int32_t w = left * 8;
        const int32_t nw = ((x > 0U && y > 0U) ? up[x - 1U] : left) * 8;
        const int32_t ne = (x + 1U < width && y > 0U) ? up[x + 1U] * 8 : n;
        const int32_t nn = (y > 0U) ? above[x] * 8 : n;
        const int32_t error_n = errors_up[x];
        const int32_t error_w = (x > 0U) ? errors[x - 1U] : 0;
        const int32_t error_nw = (x > 0U) ? errors_up[x - 1U] : error_n;
        const int32_t error_ne = (x + 1U < width) ? errors_up[x + 1U] : error_n;
        const int32_t guesses[PARTS] = {
            w + ne - n,
            n - ((error_n + error_w + error_ne) * k.error[0] >> 5),
            w - ((error_n + error_w + error_nw) * k.error[1] >> 5),
            n - ((error_nw * k.third[0] + error_n * k.third[1] + error_ne * k.third[2] + (nn - n) * k.third[3] +
                  (nw - w) * k.third[4]) >>
                 5),
        };
        uint32_t sums[PARTS];
        for (uint32_t i = 0; i < PARTS; ++i) {
            const uint32_t here = parts[x * PARTS + i] + part_left[i];
            sums[i] = here + part_corner[i] + part_outer[i] + ((x + 1U < width) ? parts[(x + 1U) * PARTS + i] : here);
        }
        int32_t guess = weigh(guesses, sums);
        if (((error_n ^ error_w) | (error_n ^ error_nw)) <= 0) {
            const int32_t low = (w < n) ? w : n;
            const int32_t high = (w < n) ? n : w;
            guess = (guess < low && guess < ne) ? ((low < ne) ? low : ne) : guess;
            guess = (guess > high && guess > ne) ? ((high > ne) ? high : ne) : guess;
        }
        const int32_t value = at[x] * 8;
        errors[x] = (int16_t)(guess - value);
        for (uint32_t i = 0; i < PARTS; ++i) {
            part_corner[i] = parts[x * PARTS + i];
            part_outer[i] = part_left[i];
            part_left[i] = (uint32_t)(abs(guesses[i] - value) + 3) >> 3U;
            parts[x * PARTS + i] = (uint16_t)part_left[i];
        }
    }
}

/* The same for the first row, where the pixel to the left stands in for all others and no errors are above. */
static void weigh_first_row(tit_strip *s, uint32_t channel, uint32_t width) {
    const int16_t *at = sample_row(s, channel, 0U);
    int16_t *errors = s->errors[channel] + s->stride;
    uint16_t *parts = s->parts[channel];
    uint32_t bold = 0; /* the errors of the guesses that ignore the last error, and of those that heed it */
    uint32_t bold_outer = 0;
    uint32_t wary = 0;
    uint32_t wary_outer = 0;
    int32_t w = 0;
    int32_t error = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const int32_t heeding = w - (error * tit_photo_weighting.error[0] >> 5);
        int32_t guess = w;
        if (error > 0) {
            const bool is_last = x + 1U == width; /* the pixel stands in for the one behind it */
            const uint32_t bold_sum = bold + bold_outer + (is_last ? bold : 0U);
            const uint32_t wary_sum = wary + wary_outer + (is_last ? wary : 0U);
            const int32_t guesses[PARTS] = {w, heeding, heeding, w};
            guess = weigh(guesses, (const uint32_t[PARTS]){bold_sum, wary_sum, wary_sum, bold_sum});
        }
        const int32_t value = at[x] * 8;
        error = guess - value;
        errors[x] = (int16_t)error;
        bold_outer = bold;
        wary_outer = wary;
        bold = (uint32_t)(abs(w - value) + 3) >> 3U;
        wary = (uint32_t)(abs(heeding - value) + 3) >> 3U;
        parts[x * PARTS] = parts[x * PARTS + 3U] = (uint16_t)bold;
        parts[x * PARTS + 1U] = parts[x * PARTS + 2U] = (uint16_t)wary;
        w = value;
    }
}

/* What the gradient leaves of a sample, with the stand-ins that the format prescribes at the edges. */
static int32_t gradient_error(const int16_t *at, const int16_t *up, uint32_t x, bool has_up) {
    const int32_t left = (x > 0U) ? at[x - 1U] : has_up ? up[0] : 0;
    const int32_t n = has_up ? up[x] : left;
    const int32_t corner = (x > 0U && has_up) ? up[x - 1U] : left;
    return at[x] - gradient(n, left, corner);
}

/* How far samples are from the plane through their neighbours, for a channel in which nothing is weighed. */
static void miss_row(tit_strip *s, uint32_t channel, uint32_t row, uint32_t width) {
    const bool has_up = s->first + row > 0U;
    const int16_t *at = sample_row(s, channel, row);
    const int16_t *up = at - s->stride;
    int16_t *errors = s->errors[channel] + (1U + row) * s->stride;
    errors[0] = (int16_t)(at[0] - (has_up ? up[0] : 0));
    for (uint32_t x = 1; x < width; ++x) {
        errors[x] = (int16_t)(at[x] - at[x - 1U] - (has_up ? up[x] - up[x - 1U] : 0));
    }
}

/* The level of what a cell is told by most: the errors around it, or how far the last guess missed. */
static uint32_t error_level(const tit_strip *s, uint32_t channel, uint32_t row, uint32_t x, uint32_t width) {
    const int16_t *errors = s->errors[channel] + (1U + row) * s->stride;
    const int16_t *errors_up = errors - s->stride;
    if (s->is_light[channel]) {
        const int32_t first = (s->first + row > 0U) ? sample_row(s, channel, row)[-(ptrdiff_t)s->stride] : 0;
        return level_of(abs((x > 0U) ? errors[x - 1U] : first), tit_miss_limits, TIT_MISS_LEVELS - 1U);
    }
    int32_t error = larger(errors_up[x], (x > 0U) ? larger(errors[x - 1U], errors_up[x - 1U]) : 0);
    error = larger(error, (x + 1U < width) ? errors_up[x + 1U] : 0);
    return level_of(error, tit_error_limits, TIT_ERROR_LEVELS - 1U);
}

/* The level of the largest slope among the samples around. */
static uint32_t slope_level(const tit_strip *s, uint32_t channel, uint32_t row, uint32_t x) {
    const bool is_light = s->is_light[channel];
    const int16_t *at = sample_row(s, channel, row) + x;
    const int16_t *up = at - s->stride;
    if (s->first + row == 0U) {
        return 0U;
    }
    int32_t slope = (x > 0U) ? larger(at[-1] - up[-1], up[-1] - up[0]) : 0;
    if (!is_light) {
        return level_of(slope, tit_slope_limits, TIT_SLOPE_LEVELS - 1U);
    }
    slope = larger(slope, larger(up[0] - up[1], up[0] - up[-(ptrdiff_t)s->stride]));
    return level_of(slope, tit_steep_limits, TIT_STEEP_LEVELS - 1U);
}

/* The cell and both numbers of one sample. */
static void describe(tit_strip *s, uint32_t channel, uint32_t row, uint32_t x, uint32_t width) {
    const bool has_up = s->first + row > 0U;
    const int16_t *at = sample_row(s, channel, row);
    const int16_t *up = at - s->stride;
    const int16_t *errors = s->errors[channel] + (1U + row) * s->stride;
    const size_t place = row * s->stride + x;
    uint32_t cell = error_level(s, channel, row, x, width) * TIT_BEFORE_LEVELS;
    if (tit_has_before(channel)) {
        const int16_t *before = sample_row(s, channel - 1U, row);
        const int32_t size = abs(gradient_error(before, before - s->stride, x, has_up));
        cell += level_of(size, tit_before_limits, TIT_BEFORE_LEVELS - 1U);
    }
    cell = cell * tit_slope_levels(s->is_light[channel]) + slope_level(s, channel, row, x);
    s->cells[place] = (uint16_t)cell;
    const uint32_t gradient_number = tit_pack_signed(gradient_error(at, up, x, has_up));
    s->gradients[place] = (uint16_t)gradient_number;
    const int32_t left = (x > 0U) ? at[x - 1U] : has_up ? up[0] : 0;
    const int32_t mean = (left + (has_up ? up[x] : left)) / 2;
    const int32_t other = s->is_light[channel] ? at[x] - mean : -((errors[x] + 3) >> 3);
    s->numbers[place] = tit_pack_signed(other) | gradient_number << 16U;
}

void tit_strip_predict(tit_strip *s, const tit_photo_group *g, uint32_t channel, bool plain) {
    const bool in_lanes = !plain && g->width >= TIT_LANES_WIDTH;
    if (s->is_light[channel]) {
        for (uint32_t row = 0; row < s->rows; ++row) {
            miss_row(s, channel, row, g->width);
        }
    } else if (s->first == 0U) {
        weigh_first_row(s, channel, g->width);
    } else if (in_lanes) {
        tit_lanes_weigh(s, channel, g->width);
    } else {
        for (uint32_t row = 0; row < s->rows; ++row) {
            weigh_row(s, channel, row, g->width);
        }
    }
    for (uint32_t row = 0; in_lanes && !s->is_light[channel] && row <= s->rows; ++row) {
        s->errors[channel][row * s->stride + g->width] = 0;
    }
    for (uint32_t row = 0; row < s->rows; ++row) {
        if (in_lanes) {
            describe(s, channel, row, 0U, g->width);
            tit_lanes_describe(s, channel, row, g->width);
            continue;
        }
        for (uint32_t x = 0; x < g->width; ++x) {
            describe(s, channel, row, x, g->width);
        }
    }
}
