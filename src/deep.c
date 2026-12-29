#include "deep.h"

#include <stdatomic.h>
#include <string.h>

#include "cells.h"
#include "layout.h"
#include "memory.h"

enum {
    BAND_ROWS = 64,
    FIRST_BITS = 8, /* of the slots of a set */
    SAMPLE_BITS = 16,
    DIFFERENCE_BITS = 17,
    COLOUR_BITS = 24, /* of a stand-in without its alpha */
    CELL_BITS = 27,
    MOST_COLOURS = 1 << 20, /* which leaves most stand-ins free, so that one is found soon */
    MOST_CELLS = 1 << 22,
    FEW_COLOURS = 4096, /* that are worth names in a picture of any size */
    NEAR = 27, /* names that are tried before any one will do */
    ALPHAS = 256,
    ALPHA_WORDS = (1 << SAMPLE_BITS) / 64,
    OPAQUE = 255,
};

static bool open_set(tit_wide_set *s) {
    *s = (tit_wide_set){.bits = FIRST_BITS};
    s->slots = tit_new_zeroed((size_t)1 << s->bits, sizeof *s->slots);
    s->values = tit_new(((size_t)1 << (s->bits - 1U)) * sizeof *s->values);
    return s->slots != NULL && s->values != NULL;
}

static void close_set(tit_wide_set *s) {
    tit_drop(s->slots);
    tit_drop(s->values);
    *s = (tit_wide_set){0};
}

static uint32_t slot_of(uint64_t value, uint32_t bits) {
    value = (value ^ value >> 29U) * UINT64_C(0x9E3779B97F4A7C15);
    return (uint32_t)(value >> (64U - bits));
}

/* The number of a value, or the count of the set when it is not there; at gets its slot. */
static uint32_t find_value(const tit_wide_set *s, uint64_t value, uint32_t *at) {
    const uint32_t mask = (uint32_t)(((size_t)1 << s->bits) - 1U);
    uint32_t slot = slot_of(value, s->bits);
    while (s->slots[slot] != 0U && s->values[s->slots[slot] - 1U] != value) {
        slot = (slot + 1U) & mask;
    }
    *at = slot;
    return (s->slots[slot] != 0U) ? s->slots[slot] - 1U : s->count;
}

/* At most half of the slots are in use. */
static bool enlarge_set(tit_wide_set *s) {
    const uint32_t bits = s->bits + 1U;
    uint64_t *values = tit_resize(s->values, ((size_t)1 << (bits - 1U)) * sizeof *values);
    s->values = (values != NULL) ? values : s->values;
    uint32_t *slots = tit_new_zeroed((size_t)1 << bits, sizeof *slots);
    if (values == NULL || slots == NULL) {
        tit_drop(slots);
        return false;
    }
    tit_drop(s->slots);
    s->slots = slots;
    s->bits = bits;
    const uint32_t mask = (uint32_t)(((size_t)1 << bits) - 1U);
    for (uint32_t i = 0; i < s->count; ++i) {
        uint32_t slot = slot_of(values[i], bits);
        while (slots[slot] != 0U) {
            slot = (slot + 1U) & mask;
        }
        slots[slot] = i + 1U;
    }
    return true;
}

/* The number of a value, which is added when it is new. UINT32_MAX when memory runs out. */
static uint32_t add_value(tit_wide_set *s, uint64_t value) {
    uint32_t slot;
    const uint32_t number = find_value(s, value, &slot);
    if (number < s->count) {
        return number;
    }
    if (s->count == (uint32_t)1 << (s->bits - 1U)) {
        return enlarge_set(s) ? add_value(s, value) : UINT32_MAX;
    }
    s->values[number] = value;
    s->slots[slot] = number + 1U;
    s->count += 1U;
    return number;
}

static uint64_t pack_colour(const int32_t samples[TIT_DEEP_CHANNELS]) {
    return (uint64_t)(uint32_t)samples[0] | (uint64_t)(uint32_t)samples[1] << SAMPLE_BITS |
           (uint64_t)(uint32_t)samples[2] << (2U * SAMPLE_BITS);
}

static void unpack_colour(uint64_t value, int32_t samples[TIT_DEEP_CHANNELS]) {
    for (uint32_t c = 0; c < 3U; ++c) {
        samples[c] = (int32_t)(value >> (c * SAMPLE_BITS) & UINT16_MAX);
    }
}

/* Differences are kept with this much added, so that none is negative. */
static const int32_t difference_zero = 1 << SAMPLE_BITS;

static uint64_t pack_difference(const int32_t samples[TIT_DEEP_CHANNELS]) {
    uint64_t value = 0;
    for (uint32_t c = 0; c < 3U; ++c) {
        value |= (uint64_t)(uint32_t)(samples[c] + difference_zero) << (c * DIFFERENCE_BITS);
    }
    return value;
}

static void unpack_difference(uint64_t value, int32_t samples[TIT_DEEP_CHANNELS]) {
    for (uint32_t c = 0; c < 3U; ++c) {
        samples[c] = (int32_t)(value >> (c * DIFFERENCE_BITS) & ((1U << DIFFERENCE_BITS) - 1U)) - difference_zero;
    }
}

/* A sample or a difference in the range of 8 bits. */
static int32_t to_byte(int32_t sample, int32_t most) {
    const int32_t half = most / 2;
    return (sample < 0) ? -((-sample * 255 + half) / most) : (sample * 255 + half) / most;
}

/*
 * A name that is tried for a value: the one that it is nearest to, then those around, and then any. least is that of a
 * channel, 0 or -255, and a channel has so many bits. UINT32_MAX when the name would leave the range.
 */
static uint32_t propose_name(uint64_t value, const int32_t near[3], uint32_t attempt, int32_t least, uint32_t bits) {
    if (attempt >= NEAR) {
        uint64_t random = (value + attempt) * UINT64_C(0x9E3779B97F4A7C15);
        random = (random ^ random >> 32U) * UINT64_C(0xD6E8FEB86659FD93);
        return (uint32_t)(random >> (64U - 3U * bits));
    }
    static const int32_t steps[3] = {0, 1, -1};
    uint32_t name = 0;
    for (uint32_t c = 0; c < 3U; ++c, attempt /= 3U) {
        const int32_t v = near[c] + steps[attempt % 3U];
        if (v < least || v > 255) {
            return UINT32_MAX;
        }
        name |= ((uint32_t)v & ((1U << bits) - 1U)) << (c * bits);
    }
    return name;
}

/* The name of a value, which gets one when it has none. The first value has the name 0. False without memory. */
static bool name_value(tit_names *n, uint64_t value, const int32_t near[3], int32_t least, uint32_t bits,
                       uint32_t *name) {
    const uint32_t before = n->values.count;
    const uint32_t number = add_value(&n->values, value);
    if (number == UINT32_MAX) {
        return false;
    }
    if (number < before) {
        *name = n->names.values[number];
        return true;
    }
    for (uint32_t attempt = 0;; ++attempt) {
        const uint32_t proposed = propose_name(value, near, attempt, least, bits);
        if (proposed == UINT32_MAX) {
            continue;
        }
        const uint32_t given = tit_colours_add(&n->names, proposed, 0U);
        if (given == UINT32_MAX) {
            return false;
        }
        if (given == before) { /* it was free */
            *name = proposed;
            return true;
        }
    }
}

static bool open_names(tit_names *n) {
    const bool has_values = open_set(&n->values);
    return tit_colours_open(&n->names) && has_values;
}

/* What a name stands for. Names that nobody gave stand for the first value. */
static uint64_t value_of(const tit_names *n, uint32_t name) {
    const uint32_t mask = (uint32_t)(((size_t)1 << n->names.bits) - 1U);
    uint32_t at = tit_colours_slot(&n->names, name);
    while (n->names.slots[at] != 0U && (uint32_t)(n->names.slots[at] >> 32U) != name) {
        at = (at + 1U) & mask;
    }
    const uint32_t number = (uint32_t)n->names.slots[at];
    return n->values.values[(number > 0U) ? number - 1U : 0U];
}

static void load_channel(const tit_deep *d, const uint8_t *from, uint32_t count, int32_t *restrict to) {
    if (d->is_wide) {
        for (uint32_t i = 0; i < count; ++i) {
            uint16_t sample;
            memcpy(&sample, from + (size_t)i * d->pixel_bytes, sizeof sample);
            to[i] = sample;
        }
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            to[i] = from[(size_t)i * d->pixel_bytes];
        }
    }
}

void tit_deep_load(const tit_deep *d, uint32_t x, uint32_t y, uint32_t count, int32_t *const rows[TIT_DEEP_CHANNELS]) {
    const uint8_t *from = d->pixels + y * d->stride + (size_t)x * d->pixel_bytes;
    const uint32_t bytes = d->is_wide ? 2U : 1U;
    for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
        if (c == 3U && !d->has_alpha) {
            for (uint32_t i = 0; i < count; ++i) {
                rows[c][i] = d->most;
            }
        } else if (c > 0U && c < 3U && d->is_grey) {
            memcpy(rows[c], rows[0], count * sizeof *rows[c]);
        } else {
            load_channel(d, from + d->places[c] * bytes, count, rows[c]);
        }
    }
}

/* Work on bands of rows, each with what one thread needs for it. */
typedef struct band {
    tit_wide_set set; /* of its colours, or of the pairs of its marks */
    uint32_t *names; /* for each of them */
    uint64_t *alphas; /* a bit for each that occurs */
} band;

typedef struct job {
    tit_deep *deep;
    band *bands;
    const tit_band *marks;
    uint32_t most; /* values that a set may have */
    uint8_t alpha_names[1 << SAMPLE_BITS];
    _Atomic bool failed;
    _Atomic bool is_unsound;
    _Atomic bool is_translucent;
    _Atomic bool is_uneven; /* samples are no multiples of what stands for them */
    _Atomic bool is_full;
} job;

static uint32_t rows_of(const tit_deep *d, uint32_t index) {
    const uint32_t left = d->height - index * BAND_ROWS;
    return (left < BAND_ROWS) ? left : BAND_ROWS;
}

/* A row of samples for each channel, in one piece of memory. */
static bool open_rows(const tit_deep *d, int32_t *rows[TIT_DEEP_CHANNELS]) {
    int32_t *memory = tit_new((size_t)d->width * TIT_DEEP_CHANNELS * sizeof *memory);
    for (uint32_t c = 0; memory != NULL && c < TIT_DEEP_CHANNELS; ++c) {
        rows[c] = memory + (size_t)c * d->width;
    }
    return memory != NULL;
}

static void round_band(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const tit_deep *d = j->deep;
    const int32_t most = d->most;
    const int32_t scale = (most % 255 == 0) ? most / 255 : 0;
    int32_t *rows[TIT_DEEP_CHANNELS];
    (void)worker;
    if (!open_rows(d, rows)) {
        atomic_store(&j->failed, true);
        return;
    }
    int32_t largest = 0;
    int32_t least_alpha = most;
    int32_t uneven = (scale == 0) ? 1 : 0;
    for (uint32_t y = index * BAND_ROWS; y < index * BAND_ROWS + rows_of(d, index); ++y) {
        uint32_t *restrict to = d->stand_in + (size_t)y * d->width;
        tit_deep_load(d, 0U, y, d->width, rows);
        memset(to, 0, d->width * sizeof *to);
        for (uint32_t c = 0; c < TIT_DEEP_CHANNELS; ++c) {
            const int32_t *restrict from = rows[c];
            for (uint32_t x = 0; x < d->width; ++x) {
                const int32_t sample = (from[x] < most) ? from[x] : most;
                const int32_t byte = (sample * 255 + most / 2) / most;
                largest = (from[x] > largest) ? from[x] : largest;
                uneven |= byte * scale ^ sample;
                to[x] |= (uint32_t)byte << (8U * c);
            }
        }
        for (uint32_t x = 0; x < d->width; ++x) {
            least_alpha = (rows[3][x] < least_alpha) ? rows[3][x] : least_alpha;
        }
    }
    if (largest > most) {
        atomic_store(&j->is_unsound, true);
    }
    if (least_alpha < most) {
        atomic_store(&j->is_translucent, true);
    }
    if (uneven != 0) {
        atomic_store(&j->is_uneven, true);
    }
    tit_drop(rows[0]);
}

static uint32_t band_count_of(const tit_deep *d) {
    return (d->height + BAND_ROWS - 1U) / BAND_ROWS;
}

bool tit_deep_open(tit_deep *deep, tit_pool *pool, const titellus_picture *picture, uint32_t bits, bool *is_sound) {
    const bool is_swapped = tit_layout_is_swapped(picture->layout);
    const bool is_grey = tit_layout_is_grey(picture->layout);
    *deep = (tit_deep){
        .pixels = picture->pixels,
        .stride = picture->stride,
        .width = picture->width,
        .height = picture->height,
        .pixel_bytes = tit_layout_bytes(picture->layout),
        .is_wide = tit_layout_is_wide(picture->layout),
        .places = {is_swapped ? 2U : 0U, 1U, is_swapped ? 0U : 2U, is_grey ? 1U : 3U},
        .is_grey = is_grey,
        .has_alpha = tit_layout_has_alpha(picture->layout),
        .most = (1 << bits) - 1,
        .stand_in = tit_new((size_t)picture->width * picture->height * sizeof *deep->stand_in),
    };
    job *j = tit_new_zeroed(1U, sizeof *j);
    if (deep->stand_in == NULL || j == NULL) {
        return false;
    }
    j->deep = deep;
    tit_pool_run(pool, band_count_of(deep), round_band, j);
    const bool ok = !atomic_load(&j->failed);
    *is_sound = !atomic_load(&j->is_unsound);
    deep->is_opaque = !atomic_load(&j->is_translucent);
    deep->scale = atomic_load(&j->is_uneven) ? 0 : deep->most / 255;
    tit_drop(j);
    return ok;
}

/* Numbers the colours of a band, which the stand-in holds until all of them have names. */
static void number_band(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const tit_deep *d = j->deep;
    band *b = &j->bands[index];
    int32_t *rows[TIT_DEEP_CHANNELS] = {NULL};
    (void)worker;
    if (atomic_load(&j->is_full)) {
        return;
    }
    b->alphas = tit_new_zeroed(ALPHA_WORDS, sizeof *b->alphas);
    bool ok = open_set(&b->set) && b->alphas != NULL && open_rows(d, rows);
    for (uint32_t y = index * BAND_ROWS; ok && y < index * BAND_ROWS + rows_of(d, index); ++y) {
        uint32_t *to = d->stand_in + (size_t)y * d->width;
        uint64_t last = UINT64_MAX;
        uint32_t number = 0;
        tit_deep_load(d, 0U, y, d->width, rows);
        for (uint32_t x = 0; ok && x < d->width; ++x) {
            const int32_t samples[TIT_DEEP_CHANNELS] = {rows[0][x], rows[1][x], rows[2][x], 0};
            const uint64_t colour = pack_colour(samples);
            if (colour != last) {
                number = add_value(&b->set, colour);
                ok = number != UINT32_MAX;
                last = colour;
            }
            const uint32_t alpha = (uint32_t)rows[3][x];
            b->alphas[alpha / 64U] |= UINT64_C(1) << (alpha % 64U);
            to[x] = number;
        }
        if (b->set.count > j->most) {
            atomic_store(&j->is_full, true);
            break;
        }
    }
    if (!ok) {
        atomic_store(&j->failed, true);
    }
    tit_drop(rows[0]);
}

/* Puts the names in the place of numbers. */
static void rename_band(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const tit_deep *d = j->deep;
    int32_t *rows[TIT_DEEP_CHANNELS];
    (void)worker;
    if (!open_rows(d, rows)) {
        atomic_store(&j->failed, true);
        return;
    }
    for (uint32_t y = index * BAND_ROWS; y < index * BAND_ROWS + rows_of(d, index); ++y) {
        uint32_t *to = d->stand_in + (size_t)y * d->width;
        if (d->has_alpha) {
            tit_deep_load(d, 0U, y, d->width, rows);
        }
        for (uint32_t x = 0; x < d->width; ++x) {
            const uint32_t alpha = d->has_alpha ? j->alpha_names[rows[3][x]] : (uint32_t)OPAQUE;
            to[x] = j->bands[index].names[to[x]] | alpha << COLOUR_BITS;
        }
    }
    tit_drop(rows[0]);
}

/* Alphas keep their order, and the last one stands for what is opaque. False when there are too many. */
static bool name_alphas(job *j, uint32_t band_count) {
    tit_deep *d = j->deep;
    uint32_t name = ALPHAS;
    d->alphas[OPAQUE] = (uint16_t)d->most;
    for (uint32_t alpha = (uint32_t)d->most + 1U; alpha-- > 0U;) {
        bool occurs = alpha == (uint32_t)d->most;
        for (uint32_t i = 0; !occurs && i < band_count; ++i) {
            occurs = (j->bands[i].alphas[alpha / 64U] >> (alpha % 64U) & 1U) != 0U;
        }
        if (!occurs) {
            continue;
        }
        if (name == 0U) {
            return false;
        }
        name -= 1U;
        d->alphas[name] = (uint16_t)alpha;
        j->alpha_names[alpha] = (uint8_t)name;
    }
    return true;
}

/* Names all that the bands found, one band after the other, so that it is the same for any number of threads. */
static bool name_bands(job *j, tit_names *names, uint32_t band_count, bool are_cells) {
    const int32_t most = j->deep->most;
    for (uint32_t i = 0; i < band_count && !atomic_load(&j->is_full); ++i) {
        band *b = &j->bands[i];
        b->names = tit_new((b->set.count + 1U) * sizeof *b->names);
        if (b->names == NULL) {
            return false;
        }
        for (uint32_t k = 0; !are_cells && k < b->set.count; ++k) {
            int32_t samples[TIT_DEEP_CHANNELS];
            unpack_colour(b->set.values[k], samples);
            const int32_t near[3] = {to_byte(samples[0], most), to_byte(samples[1], most), to_byte(samples[2], most)};
            if (!name_value(names, b->set.values[k], near, 0, 8U, &b->names[k])) {
                return false;
            }
        }
        for (uint32_t k = 0; are_cells && k < b->set.count; ++k) {
            const uint64_t pair = b->set.values[k];
            if (!tit_deep_add_cell(j->deep, (uint32_t)pair, (uint32_t)(pair >> 32U), &b->names[k])) {
                return false;
            }
        }
        if (names->values.count > j->most) {
            atomic_store(&j->is_full, true);
        }
    }
    return true;
}

static void close_job(job *j, uint32_t band_count) {
    for (uint32_t i = 0; j->bands != NULL && i < band_count; ++i) {
        close_set(&j->bands[i].set);
        tit_drop(j->bands[i].names);
        tit_drop(j->bands[i].alphas);
    }
    tit_drop(j->bands);
    tit_drop(j);
}

bool tit_deep_name_colours(tit_deep *deep, tit_pool *pool, bool *fits) {
    *fits = true;
    if (deep->scale > 0) {
        for (uint32_t i = 0; i < ALPHAS; ++i) {
            deep->alphas[i] = (uint16_t)((int32_t)i * deep->scale);
        }
        return true;
    }
    const uint32_t band_count = band_count_of(deep);
    const uint64_t area = (uint64_t)deep->width * deep->height;
    const uint64_t worth = area / 2U + FEW_COLOURS;
    static const int32_t black[3] = {0};
    static const int32_t no_difference[TIT_DEEP_CHANNELS] = {0};
    uint32_t name;
    job *j = tit_new_zeroed(1U, sizeof *j);
    bool ok = j != NULL;
    if (ok) {
        j->deep = deep;
        j->most = (worth < MOST_COLOURS) ? (uint32_t)worth : MOST_COLOURS;
        j->bands = tit_new_zeroed(band_count, sizeof *j->bands);
        /* What stands for black is 0, that being the ground of regions, and so is a cell without a difference. */
        ok = j->bands != NULL && open_names(&deep->colours) && open_names(&deep->cells) && open_set(&deep->pairs) &&
             name_value(&deep->colours, 0U, black, 0, 8U, &name) &&
             name_value(&deep->cells, pack_difference(no_difference), black, -255, 9U, &name);
    }
    if (ok) {
        tit_pool_run(pool, band_count, number_band, j);
        ok = !atomic_load(&j->failed);
    }
    if (ok && !atomic_load(&j->is_full) && !name_alphas(j, band_count)) {
        atomic_store(&j->is_full, true);
    }
    ok = ok && name_bands(j, &deep->colours, band_count, false);
    if (ok && !atomic_load(&j->is_full)) {
        tit_pool_run(pool, band_count, rename_band, j);
        ok = !atomic_load(&j->failed);
    }
    *fits = ok && !atomic_load(&j->is_full);
    if (j != NULL) {
        close_job(j, band_count);
    }
    return ok;
}

void tit_deep_colour_samples(const tit_deep *d, uint32_t colour, int32_t samples[TIT_DEEP_CHANNELS]) {
    samples[3] = d->alphas[colour >> COLOUR_BITS];
    if (d->scale == 0) {
        unpack_colour(value_of(&d->colours, colour & ((1U << COLOUR_BITS) - 1U)), samples);
        return;
    }
    for (uint32_t c = 0; c < 3U; ++c) {
        samples[c] = (int32_t)(colour >> (8U * c) & 255U) * d->scale;
    }
}

void tit_deep_cell_samples(const tit_deep *d, uint32_t cell, int32_t samples[TIT_DEEP_CHANNELS]) {
    samples[3] = 0;
    if ((cell & TIT_COLOUR_CELL) != 0U) {
        const uint32_t colour = (cell & 0xFFU) | (cell >> 1U & 0xFF00U) | (cell >> 2U & 0xFF0000U);
        tit_deep_colour_samples(d, colour, samples);
        samples[3] = 0;
    } else if (cell == 0U) {
        samples[0] = samples[1] = samples[2] = 0;
    } else if (d->scale == 0) {
        unpack_difference(value_of(&d->cells, cell), samples);
    } else {
        for (uint32_t c = 0; c < 3U; ++c) {
            samples[c] = tit_cell_channel(cell, c) * d->scale;
        }
    }
}

static uint64_t pair_of(uint32_t colour, uint32_t ground) {
    const uint32_t mask = (1U << COLOUR_BITS) - 1U;
    return (uint64_t)(ground & mask) << 32U | (colour & mask);
}

uint32_t tit_deep_cell(const tit_deep *d, uint32_t colour, uint32_t ground) {
    if (d->scale > 0) {
        return tit_spread_difference(tit_spread_pixel(colour), tit_spread_pixel(ground));
    }
    uint32_t slot;
    return d->cell_of_pair[find_value(&d->pairs, pair_of(colour, ground), &slot)];
}

bool tit_deep_add_cell(tit_deep *d, uint32_t colour, uint32_t ground, uint32_t *cell) {
    if (d->scale > 0) {
        *cell = tit_deep_cell(d, colour, ground);
        return true;
    }
    const uint32_t before = d->pairs.count;
    const uint32_t number = add_value(&d->pairs, pair_of(colour, ground));
    if (number == UINT32_MAX) {
        return false;
    }
    if (number == before) {
        uint32_t *cells = tit_grow(d->cell_of_pair, &d->pair_room, (size_t)before + 1U, sizeof *cells);
        if (cells == NULL) {
            return false;
        }
        d->cell_of_pair = cells;
        int32_t samples[TIT_DEEP_CHANNELS];
        int32_t base[TIT_DEEP_CHANNELS];
        int32_t near[3];
        tit_deep_colour_samples(d, colour, samples);
        tit_deep_colour_samples(d, ground, base);
        for (uint32_t c = 0; c < 3U; ++c) {
            samples[c] -= base[c];
            near[c] = to_byte(samples[c], d->most);
        }
        if (!name_value(&d->cells, pack_difference(samples), near, -255, 9U, &cells[number])) {
            return false;
        }
    }
    *cell = d->cell_of_pair[number];
    return true;
}

static void pair_band(void *context, uint32_t worker, uint32_t index) {
    job *j = context;
    const tit_deep *d = j->deep;
    band *b = &j->bands[index];
    const tit_band *marks = &j->marks[index];
    (void)worker;
    bool ok = open_set(&b->set);
    for (uint32_t row = 0; ok && row < marks->rows; ++row) {
        const uint32_t *pixels = d->stand_in + (size_t)(marks->first + row) * d->width;
        for (uint32_t i = tit_band_marks(marks, row); ok && i < marks->mark_ends[row]; ++i) {
            const tit_mark *m = &marks->marks[i];
            uint32_t last = 0;
            for (uint32_t x = m->x; ok && m->region == 0U && x < m->end; ++x) {
                if (x == m->x || pixels[x] != last) {
                    last = pixels[x];
                    ok = add_value(&b->set, pair_of(last, m->base)) != UINT32_MAX;
                }
            }
        }
    }
    if (!ok) {
        atomic_store(&j->failed, true);
    }
}

bool tit_deep_name_cells(tit_deep *deep, tit_pool *pool, const tit_band *bands, uint32_t band_count, bool *fits) {
    *fits = true;
    if (deep->scale > 0) {
        return true;
    }
    job *j = tit_new_zeroed(1U, sizeof *j);
    bool ok = j != NULL;
    if (ok) {
        j->deep = deep;
        j->marks = bands;
        j->most = MOST_CELLS;
        j->bands = tit_new_zeroed(band_count, sizeof *j->bands);
        ok = j->bands != NULL;
    }
    if (ok) {
        tit_pool_run(pool, band_count, pair_band, j);
        ok = !atomic_load(&j->failed) && name_bands(j, &deep->cells, band_count, true);
    }
    *fits = ok && !atomic_load(&j->is_full);
    if (j != NULL) {
        close_job(j, band_count);
    }
    return ok;
}
