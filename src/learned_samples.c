#include "learned_samples.h"

#include <string.h>

#include "memory.h"
#include "sort.h"
#include "tree.h"

enum {
    LOOKED_AT = 1024, /* samples, about, to place the cuts of a property */
    VALUES = 1 << 16, /* of a property, which is kept within 16 bits */
    MIDDLE = VALUES / 2,
    PLANE_BEFORE = TIT_BEFORE, /* the first property that asks about the plane before */
};

/* The samples around each one of a row, with the format's stand-ins at the edges. */
typedef enum side {
    LEFT,
    UP,
    UP_LEFT,
    UP_RIGHT,
    UP_UP,
    LEFT_LEFT,
    OFF, /* what the gradient leaves of a sample */
    GUESS, /* room for what a predictor says, or for the values of a property */
    NOTHING, /* zeros */
    SIDES,
} side;

/* What filling the samples takes besides. */
typedef struct collector {
    tit_learned_samples *samples;
    int32_t *rows[SIDES];
    uint16_t *values; /* of the properties of all samples, MIDDLE more than they are */
    uint64_t *keys; /* and room to sort them */
    uint8_t *step_of; /* for each value */
    uint8_t *token_of; /* for each number */
} collector;

static int32_t size_of(int32_t v) {
    return (v < 0) ? -v : v;
}

static int32_t gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    return (up_left >= high) ? low : (up_left <= low) ? high : left + up - up_left;
}

/* Collects what lies around the samples of a row. */
static void look_around(const collector *c, const tit_learned_plane *p, uint32_t y) {
    const uint32_t width = p->width;
    const int32_t *row = p->samples + (size_t)y * width;
    const int32_t *up = (y > 0U) ? row - width : row;
    int32_t *const *to = c->rows;
    to[LEFT][0] = (y > 0U) ? up[0] : 0;
    memcpy(to[LEFT] + 1, row, (width - 1U) * sizeof *row);
    to[LEFT_LEFT][0] = to[LEFT][0];
    memcpy(to[LEFT_LEFT] + 1, to[LEFT], (width - 1U) * sizeof *row);
    if (width > 1U) {
        to[LEFT_LEFT][1] = row[0];
    }
    if (y == 0U) {
        for (uint32_t k = UP; k <= UP_UP; ++k) {
            memcpy(to[k], to[LEFT], width * sizeof *row);
        }
        return;
    }
    memcpy(to[UP], up, width * sizeof *row);
    to[UP_LEFT][0] = to[LEFT][0];
    memcpy(to[UP_LEFT] + 1, up, (width - 1U) * sizeof *row);
    memcpy(to[UP_RIGHT], up + 1, (width - 1U) * sizeof *row);
    to[UP_RIGHT][width - 1U] = up[width - 1U];
    memcpy(to[UP_UP], (y > 1U) ? up - width : up, width * sizeof *row);
}

/* What a predictor says of each sample of a row. */
static void guess_row(int32_t *const *r, uint32_t width, tit_predictor predictor) {
    const int32_t *restrict left = r[LEFT];
    const int32_t *restrict up = r[UP];
    const int32_t *restrict up_left = r[UP_LEFT];
    int32_t *restrict to = r[GUESS];
    switch (predictor) {
    case TIT_PREDICT_ZERO:
        memset(to, 0, width * sizeof *to);
        break;
    case TIT_PREDICT_MEAN:
        for (uint32_t x = 0; x < width; ++x) {
            to[x] = (left[x] + up[x]) / 2;
        }
        break;
    case TIT_PREDICT_SELECT:
        for (uint32_t x = 0; x < width; ++x) {
            to[x] = (size_of(up[x] - up_left[x]) < size_of(left[x] - up_left[x])) ? left[x] : up[x];
        }
        break;
    case TIT_PREDICT_GRADIENT:
        for (uint32_t x = 0; x < width; ++x) {
            to[x] = gradient(left[x], up[x], up_left[x]);
        }
        break;
    default:
        memcpy(to, (predictor == TIT_PREDICT_LEFT) ? left : up, width * sizeof *to);
    }
}

/* Fills in what each predictor leaves of a row. The first sample has the number at. */
static void put_numbers(const collector *c, const int32_t *row, uint32_t width, uint32_t at) {
    const tit_learned_samples *s = c->samples;
    const int32_t *guess = c->rows[GUESS];
    for (uint32_t p = 0; p < TIT_LEARNED_PREDICTORS; ++p) {
        uint16_t *numbers = s->numbers + (size_t)p * s->count + at;
        uint8_t *tokens = s->tokens + (size_t)p * s->count + at;
        guess_row(c->rows, width, (tit_predictor)p);
        for (uint32_t x = 0; x < width; ++x) {
            numbers[x] = (uint16_t)tit_pack_signed(row[x] - guess[x]);
        }
        for (uint32_t x = 0; x < width; ++x) {
            tokens[x] = c->token_of[numbers[x]];
        }
    }
}

/* Keeps the values of a property for a row: a less b. */
static void put_values(const collector *c, uint32_t property, uint32_t at, uint32_t width, const int32_t *a,
                       const int32_t *b) {
    uint16_t *to = c->values + (size_t)property * c->samples->count + at;
    for (uint32_t x = 0; x < width; ++x) {
        const int32_t value = a[x] - b[x] + MIDDLE;
        to[x] = (uint16_t)((value < 0) ? 0 : (value >= VALUES) ? VALUES - 1 : value);
    }
}

/* The same for the values that lie in the room for guesses, and for their sizes. */
static void put_own(const collector *c, uint32_t property, uint32_t at, uint32_t width) {
    put_values(c, property, at, width, c->rows[GUESS], c->rows[NOTHING]);
}

static void put_sizes(const collector *c, uint32_t property, uint32_t at, uint32_t width, const int32_t *a) {
    int32_t *room = c->rows[GUESS];
    for (uint32_t x = 0; x < width; ++x) {
        room[x] = size_of(a[x]);
    }
    put_own(c, property, at, width);
}

/* Fills in the properties that ask about the samples around those of a row. */
static void put_near(const collector *c, uint32_t plane, uint32_t y, uint32_t width, uint32_t at) {
    int32_t *const *r = c->rows;
    int32_t *room = r[GUESS];
    for (uint32_t x = 0; x < width; ++x) {
        room[x] = (int32_t)plane;
    }
    put_own(c, TIT_CHANNEL, at, width);
    for (uint32_t x = 0; x < width; ++x) {
        room[x] = (int32_t)y;
    }
    put_own(c, TIT_ROW, at, width);
    for (uint32_t x = 0; x < width; ++x) {
        room[x] = (int32_t)x;
    }
    put_own(c, TIT_COLUMN, at, width);
    put_sizes(c, TIT_UP_SIZE, at, width, r[UP]);
    put_sizes(c, TIT_LEFT_SIZE, at, width, r[LEFT]);
    put_values(c, TIT_UP, at, width, r[UP], r[NOTHING]);
    put_values(c, TIT_LEFT, at, width, r[LEFT], r[NOTHING]);
    for (uint32_t x = 0; x < width; ++x) {
        room[x] = r[LEFT][x] + r[UP][x] - r[UP_LEFT][x];
    }
    put_own(c, TIT_GRADIENT, at, width);
    memmove(room + 1, room, (width - 1U) * sizeof *room);
    room[0] = 0;
    put_values(c, TIT_LEFT_LESS_GUESS, at, width, r[LEFT], room);
    put_values(c, TIT_LEFT_SLOPE, at, width, r[LEFT], r[UP_LEFT]);
    put_values(c, TIT_UP_SLOPE, at, width, r[UP_LEFT], r[UP]);
    put_values(c, TIT_RIGHT_SLOPE, at, width, r[UP], r[UP_RIGHT]);
    put_values(c, TIT_UPPER_SLOPE, at, width, r[UP], r[UP_UP]);
    put_values(c, TIT_OUTER_SLOPE, at, width, r[LEFT], r[LEFT_LEFT]);
}

/* Fills in the properties that ask about the plane before: its sample there, and what the gradient leaves of it. */
static void put_before(const collector *c, const tit_learned_plane *before, uint32_t y, uint32_t at) {
    const uint32_t width = before->width;
    const int32_t *row = before->samples + (size_t)y * width;
    int32_t *off = c->rows[OFF];
    look_around(c, before, y);
    guess_row(c->rows, width, TIT_PREDICT_GRADIENT);
    for (uint32_t x = 0; x < width; ++x) {
        off[x] = row[x] - c->rows[GUESS][x];
    }
    put_values(c, PLANE_BEFORE + 1U, at, width, row, c->rows[NOTHING]);
    put_values(c, PLANE_BEFORE + 3U, at, width, off, c->rows[NOTHING]);
    put_sizes(c, PLANE_BEFORE, at, width, row);
    put_sizes(c, PLANE_BEFORE + 2U, at, width, off);
}

/* Fills in all about the samples of a plane but the cuts and steps. The first one has the number at. */
static void look_at_plane(const collector *c, const tit_learned_plane *planes, uint32_t plane, uint32_t at) {
    const tit_learned_plane *p = &planes[plane];
    const tit_learned_plane *before = (plane > 0U && !planes[plane - 1U].is_palette) ? p - 1 : NULL;
    for (uint32_t y = 0; y < p->height; ++y) {
        look_around(c, p, y);
        put_numbers(c, p->samples + (size_t)y * p->width, p->width, at);
        put_near(c, plane, y, p->width, at);
        if (before != NULL) {
            put_before(c, before, y, at);
        }
        at += p->width;
    }
}

/* How many of the sorted keys from this one on are alike. */
static uint32_t alike_from(const uint64_t *keys, uint32_t first, uint32_t count) {
    uint32_t i = first + 1U;
    while (i < count && keys[i] == keys[first]) {
        i += 1U;
    }
    return i - first;
}

/* Places the cuts of a property so that about equally many samples lie between two, and common values stand alone. */
static uint32_t place_cuts(const collector *c, uint32_t count, int32_t *cuts) {
    const uint64_t *keys = c->keys;
    uint32_t kinds = 0;
    for (uint32_t i = 0; i < count; i += alike_from(keys, i, count)) {
        kinds += 1U;
    }
    const uint32_t least = (kinds <= TIT_LEARNED_CUTS) ? 1U : count / (TIT_LEARNED_CUTS / 2U) + 1U;
    uint32_t placed = 0;
    uint32_t value = 0; /* the first one that has no step yet */
    uint32_t between = 0;
    for (uint32_t i = 0, alike = alike_from(keys, 0U, count); i + alike < count;) {
        const uint32_t next = alike_from(keys, i + alike, count);
        between += alike;
        if (between >= least || next >= least) {
            const uint32_t cut = (uint32_t)keys[i];
            memset(c->step_of + value, (int)placed, cut + 1U - value);
            cuts[placed++] = (int32_t)cut - MIDDLE;
            value = cut + 1U;
            between = 0;
        }
        i += alike;
        alike = next;
    }
    memset(c->step_of + value, (int)placed, VALUES - value);
    return placed;
}

static void cut_property(const collector *c, uint32_t property) {
    tit_learned_samples *s = c->samples;
    const uint16_t *values = c->values + (size_t)property * s->count;
    const uint32_t step = s->count / LOOKED_AT + 1U;
    uint32_t count = 0;
    for (uint32_t i = 0; i < s->count; i += step) {
        c->keys[count++] = values[i];
    }
    tit_sort_keys(c->keys, c->keys + count, count, 0U, 16U);
    s->cut_counts[property] = (uint8_t)place_cuts(c, count, s->cuts[property]);
    uint8_t *steps = s->steps + (size_t)property * s->count;
    for (uint32_t i = 0; i < s->count; ++i) {
        steps[i] = c->step_of[values[i]];
    }
}

static bool open_collector(collector *c, tit_learned_samples *s, uint32_t width) {
    const size_t properties = (size_t)s->count * TIT_LEARNED_PROPERTIES;
    const size_t numbers = (size_t)s->count * TIT_LEARNED_PREDICTORS;
    s->numbers = tit_new(numbers * sizeof *s->numbers);
    s->tokens = tit_new(numbers);
    s->steps = tit_new(properties);
    *c = (collector){
        .samples = s,
        .values = tit_new(properties * sizeof *c->values),
        .keys = tit_new((size_t)2 * (LOOKED_AT + 1) * sizeof *c->keys),
        .step_of = tit_new(VALUES),
        .token_of = tit_new(VALUES),
    };
    c->rows[0] = tit_new_zeroed((size_t)SIDES * width, sizeof *c->rows[0]);
    if (s->numbers == NULL || s->tokens == NULL || s->steps == NULL || c->values == NULL || c->keys == NULL ||
        c->step_of == NULL || c->token_of == NULL || c->rows[0] == NULL) {
        return false;
    }
    for (uint32_t i = 1; i < SIDES; ++i) {
        c->rows[i] = c->rows[0] + (size_t)i * width;
    }
    for (size_t i = 0; i < properties; ++i) {
        c->values[i] = MIDDLE;
    }
    for (uint32_t i = 0; i < VALUES; ++i) {
        c->token_of[i] = (uint8_t)tit_tokenize(tit_learned_config, i).token;
    }
    return true;
}

bool tit_learned_collect(tit_learned_samples *s, const tit_learned_plane *planes, uint32_t count) {
    *s = (tit_learned_samples){0};
    uint32_t width = 0;
    for (uint32_t i = 0; i < count; ++i) {
        s->count += planes[i].width * planes[i].height;
        width = (planes[i].width > width) ? planes[i].width : width;
    }
    collector c;
    const bool ok = open_collector(&c, s, width);
    for (uint32_t i = 0, at = 0; ok && i < count; at += planes[i].width * planes[i].height, ++i) {
        look_at_plane(&c, planes, i, at);
    }
    for (uint32_t p = 0; ok && p < TIT_LEARNED_PROPERTIES; ++p) {
        cut_property(&c, p);
    }
    tit_drop(c.values);
    tit_drop(c.keys);
    tit_drop(c.step_of);
    tit_drop(c.token_of);
    tit_drop(c.rows[0]);
    return ok;
}

void tit_learned_close(tit_learned_samples *s) {
    tit_drop(s->numbers);
    tit_drop(s->tokens);
    tit_drop(s->steps);
    *s = (tit_learned_samples){0};
}
