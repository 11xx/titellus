#include "read_transform.h"

enum {
    COLOUR_TYPES = 42,
    COLOUR_KINDS = 7, /* for each order of the three planes */
    COLOUR_LUMA = 6,
    MAX_HALVINGS = 30,
    SMALLEST_SQUEEZED = 8,
    DEFAULT_SQUEEZES = 72, /* more than halving both sides down to 8 takes */
    BUILT_IN_DELTAS = 72,
    SMALL_CUBE = 64, /* the colours behind a palette: four steps for each of three channels */
};

/* Colours below a palette stand for these differences, or for their opposites. */
static const int16_t built_in_deltas[BUILT_IN_DELTAS][3] = {
    {0, 0, 0},       {4, 4, 4},       {11, 0, 0},      {0, 0, -13},     {0, -12, 0},     {-10, -10, -10},
    {-18, -18, -18}, {-27, -27, -27}, {-18, -18, 0},   {0, 0, -32},     {-32, 0, 0},     {-37, -37, -37},
    {0, -32, -32},   {24, 24, 45},    {50, 50, 50},    {-45, -24, -24}, {-24, -45, -45}, {0, -24, -24},
    {-34, -34, 0},   {-24, 0, -24},   {-45, -45, -24}, {64, 64, 64},    {-32, 0, -32},   {0, -32, 0},
    {-32, 0, 32},    {-24, -45, -24}, {45, 24, 45},    {24, -24, -45},  {-45, -24, 24},  {80, 80, 80},
    {64, 0, 0},      {0, 0, -64},     {0, -64, -64},   {-24, -24, 45},  {96, 96, 96},    {64, 64, 0},
    {45, -24, -24},  {34, -34, 0},    {112, 112, 112}, {24, -45, -45},  {45, 45, -24},   {0, -32, 32},
    {24, -24, 45},   {0, 96, 96},     {45, -24, 24},   {24, -45, -24},  {-24, -45, 24},  {0, -64, 0},
    {96, 0, 0},      {128, 128, 128}, {64, 0, 64},     {144, 144, 144}, {96, 96, 0},     {-36, -36, 36},
    {45, -24, -45},  {45, -45, -24},  {0, 0, -96},     {0, 128, 128},   {0, 96, 0},      {45, 24, -45},
    {-128, 0, 0},    {24, -45, 24},   {-45, 24, -45},  {64, 0, -64},    {64, -64, -64},  {96, 0, 96},
    {45, -45, 24},   {24, 45, -45},   {64, 64, -64},   {128, 128, 0},   {0, 0, -128},    {-24, 45, -45},
};

static const tit_u32 first_field = {.offset = {0U, 8U, 72U, 1096U}, .bits = {3U, 6U, 10U, 13U}};

static bool is_range(const tit_modular *m, uint32_t first, uint32_t count) {
    if (first >= m->count || count > m->count - first || (first < m->meta && first + count > m->meta)) {
        return false;
    }
    const tit_plane *a = &m->planes[first];
    for (uint32_t i = 1; i < count; ++i) {
        const tit_plane *b = a + i;
        if (a->width != b->width || a->height != b->height || a->shift_x != b->shift_x || a->shift_y != b->shift_y) {
            return false;
        }
    }
    return true;
}

static titellus_status start_palette(tit_guard *guard, tit_in *in, tit_modular *m, tit_transform *t) {
    static const tit_u32 planes_field = {.offset = {1U, 3U, 4U, 1U}, .bits = {0U, 0U, 0U, 13U}};
    static const tit_u32 colours_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    static const tit_u32 deltas_field = {.offset = {0U, 1U, 257U, 1281U}, .bits = {0U, 8U, 10U, 16U}};
    t->first = tit_in_read_u32(in, &first_field);
    t->planes = tit_in_read_u32(in, &planes_field);
    const uint32_t colours = tit_in_read_u32(in, &colours_field);
    t->deltas = tit_in_read_u32(in, &deltas_field);
    t->predictor = (tit_predictor)tit_in_read(in, 4U);
    if ((uint32_t)t->predictor >= TIT_PREDICTORS || !is_range(m, t->first, t->planes)) {
        return TITELLUS_DAMAGED;
    }
    t->on_palettes = t->first < m->meta;
    m->meta -= t->on_palettes ? t->planes - 1U : 0U;
    m->meta += 1U;
    tit_modular_remove(guard, m, t->first + 1U, t->planes - 1U);
    const tit_plane palette = {
        .width = colours + t->deltas,
        .height = t->planes,
        .shift_x = -1,
        .shift_y = -1,
    };
    return tit_modular_insert(guard, m, 0U, palette);
}

/* Without a list of its own, a squeeze halves the second and third plane first and then all of them in turns. */
static void list_default_squeezes(const tit_modular *m, tit_transform *t) {
    const tit_plane *p = &m->planes[m->meta];
    const uint32_t planes = m->count - m->meta;
    uint32_t w = p->width;
    uint32_t h = p->height;
    tit_squeeze *s = t->squeezes;
    if (planes > 2U && p[1].width == w && p[1].height == h) {
        *s++ = (tit_squeeze){.horizontal = true, .first = m->meta + 1U, .count = 2U};
        *s++ = (tit_squeeze){.first = m->meta + 1U, .count = 2U};
    }
    bool horizontal = w > h;
    while (w > SMALLEST_SQUEEZED || h > SMALLEST_SQUEEZED) {
        uint32_t *side = horizontal ? &w : &h;
        if (*side > SMALLEST_SQUEEZED) {
            *s++ = (tit_squeeze){.horizontal = horizontal, .in_place = true, .first = m->meta, .count = planes};
            *side = (*side + 1U) / 2U;
        }
        horizontal = !horizontal;
    }
    t->squeeze_count = (uint32_t)(s - t->squeezes);
}

static titellus_status squeeze_planes(tit_guard *guard, tit_modular *m, const tit_squeeze *s) {
    if (s->first >= m->count || s->count > m->count - s->first) {
        return TITELLUS_DAMAGED;
    }
    if (s->first < m->meta) {
        if (s->first + s->count > m->meta || !s->in_place) {
            return TITELLUS_DAMAGED;
        }
        m->meta += s->count;
    }
    const uint32_t behind = s->in_place ? s->first + s->count : m->count;
    for (uint32_t i = 0; i < s->count; ++i) {
        tit_plane *p = &m->planes[s->first + i];
        if (tit_plane_is_empty(p) || p->shift_x > MAX_HALVINGS || p->shift_y > MAX_HALVINGS) {
            return TITELLUS_DAMAGED;
        }
        tit_plane lost = *p;
        uint32_t *side = s->horizontal ? &p->width : &p->height;
        uint32_t *lost_side = s->horizontal ? &lost.width : &lost.height;
        int32_t *shift = s->horizontal ? &p->shift_x : &p->shift_y;
        *lost_side = *side / 2U;
        *side -= *lost_side;
        *shift += (*shift >= 0) ? 1 : 0;
        lost.shift_x = p->shift_x;
        lost.shift_y = p->shift_y;
        lost.data = NULL;
        lost.borrowed = false;
        const titellus_status status = tit_modular_insert(guard, m, behind + i, lost);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

static titellus_status start_squeeze(tit_guard *guard, tit_in *in, tit_modular *m, tit_transform *t) {
    static const tit_u32 list_field = {.offset = {0U, 1U, 9U, 41U}, .bits = {0U, 4U, 6U, 8U}};
    static const tit_u32 planes_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 4U}};
    const uint32_t listed = tit_in_read_u32(in, &list_field);
    t->squeezes = tit_guard_alloc(guard, (listed == 0U) ? DEFAULT_SQUEEZES : listed, sizeof *t->squeezes);
    if (t->squeezes == NULL) {
        return tit_guard_status(guard);
    }
    if (listed == 0U) {
        if (m->count == m->meta) {
            return TITELLUS_DAMAGED;
        }
        list_default_squeezes(m, t);
    }
    for (uint32_t i = 0; i < listed; ++i) {
        const bool horizontal = tit_in_flag(in);
        const bool in_place = tit_in_flag(in);
        const uint32_t first = tit_in_read_u32(in, &first_field);
        const uint32_t count = tit_in_read_u32(in, &planes_field);
        t->squeezes[i] = (tit_squeeze){.horizontal = horizontal, .in_place = in_place, .first = first, .count = count};
        t->squeeze_count = i + 1U;
    }
    for (uint32_t i = 0; i < t->squeeze_count; ++i) {
        const titellus_status status = squeeze_planes(guard, m, &t->squeezes[i]);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return TITELLUS_OK;
}

titellus_status tit_transform_read(tit_guard *guard, tit_in *in, tit_modular *m, tit_transform *t) {
    static const tit_u32 type_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    *t = (tit_transform){0};
    const uint32_t kind = tit_in_read(in, 2U);
    switch (kind) {
    case TIT_TRANSFORM_COLOUR:
        t->kind = TIT_TRANSFORM_COLOUR;
        t->first = tit_in_read_u32(in, &first_field);
        t->colour_type = tit_in_read_u32(in, &type_field);
        t->on_palettes = t->first < m->meta;
        return (t->colour_type < COLOUR_TYPES && is_range(m, t->first, 3U)) ? TITELLUS_OK : TITELLUS_DAMAGED;
    case TIT_TRANSFORM_PALETTE:
        t->kind = TIT_TRANSFORM_PALETTE;
        return start_palette(guard, in, m, t);
    case TIT_TRANSFORM_SQUEEZE:
        t->kind = TIT_TRANSFORM_SQUEEZE;
        return start_squeeze(guard, in, m, t);
    default:
        return TITELLUS_DAMAGED;
    }
}

void tit_transform_close(tit_guard *guard, tit_transform *t) {
    tit_guard_free(guard, t->squeezes);
    *t = (tit_transform){0};
}

bool tit_transform_is_local(const tit_transform *t) {
    return t->kind == TIT_TRANSFORM_COLOUR || (t->kind == TIT_TRANSFORM_PALETTE && t->predictor == TIT_PREDICT_ZERO);
}

/* Samples of broken files may leave the range of their type, and then wrap around. */
static inline int32_t add(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

static void undo_colour_row(uint32_t kind, int32_t *a, int32_t *b, int32_t *c, uint32_t width) {
    if (kind == COLOUR_LUMA) {
        for (uint32_t x = 0; x < width; ++x) {
            const int32_t rest = add(a[x], -(c[x] >> 1));
            const int32_t third = add(rest, -(b[x] >> 1));
            a[x] = add(third, b[x]);
            b[x] = add(c[x], rest);
            c[x] = third;
        }
        return;
    }
    for (uint32_t x = 0; (kind & 1U) != 0U && x < width; ++x) {
        c[x] = add(c[x], a[x]);
    }
    if (kind >> 1U == 1U) {
        for (uint32_t x = 0; x < width; ++x) {
            b[x] = add(b[x], a[x]);
        }
    } else if (kind >> 1U == 2U) {
        for (uint32_t x = 0; x < width; ++x) {
            b[x] = add(b[x], add(a[x], c[x]) >> 1);
        }
    }
}

static void undo_colour(tit_modular *m, const tit_transform *t) {
    tit_plane *p = m->planes + t->first;
    const uint32_t kind = t->colour_type % COLOUR_KINDS;
    for (uint32_t y = 0; kind != 0U && p->width > 0U && y < p->height; ++y) {
        undo_colour_row(kind, p[0].data + y * p[0].stride, p[1].data + y * p[1].stride, p[2].data + y * p[2].stride,
                        p->width);
    }
    const uint32_t order = t->colour_type / COLOUR_KINDS;
    const tit_plane was[3] = {p[0], p[1], p[2]};
    p[order % 3U] = was[0];
    p[(order + 1U + order / 3U) % 3U] = was[1];
    p[(order + 2U - order / 3U) % 3U] = was[2];
}

/* The colour that a number outside of the palette stands for. */
static int32_t colour_outside(int32_t index, uint32_t channel, uint32_t colours, uint32_t depth) {
    if (channel >= 3U) {
        return 0;
    }
    if (index < 0) {
        const uint32_t i = (uint32_t)(-(index + 1)) % (2U * BUILT_IN_DELTAS - 1U);
        const int32_t delta = built_in_deltas[(i + 1U) >> 1U][channel];
        return ((i & 1U) != 0U) ? delta : -delta;
    }
    const uint32_t full = (1U << depth) - 1U;
    uint32_t i = (uint32_t)index - colours;
    if (i < SMALL_CUBE) {
        return (int32_t)(((i >> (2U * channel)) % 4U * full >> 2U) + (1U << ((depth > 3U) ? depth - 3U : 0U)));
    }
    i -= SMALL_CUBE;
    i /= (channel == 0U) ? 1U : (channel == 1U) ? 5U : 25U;
    return (int32_t)(i % 5U * full >> 2U);
}

static inline int32_t colour_at(const tit_plane *palette, int32_t index, uint32_t channel, uint32_t depth) {
    if ((uint32_t)index < palette->width) {
        return palette->data[channel * palette->stride + (uint32_t)index];
    }
    return colour_outside(index, channel, palette->width, depth);
}

/* Writes one channel from the numbers of the colours; the deltas among them are added to predictions. */
static titellus_status undo_palette_channel(tit_guard *guard, const tit_modular *m, const tit_transform *t,
                                            const tit_plane *indices, uint32_t channel, tit_plane *to) {
    const bool weighted = t->predictor == TIT_PREDICT_WEIGHTED;
    const bool local = tit_transform_is_local(t);
    const tit_plane *palette = &m->planes[0];
    tit_weighted w = {0};
    if (weighted) {
        const titellus_status status = tit_weighted_open(guard, &m->weights, to->width, &w);
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    for (uint32_t y = 0; y < to->height; ++y) {
        const int32_t *from = indices->data + (size_t)y * indices->stride;
        int32_t *row = to->data + (size_t)y * to->stride;
        for (uint32_t x = 0; local && x < to->width; ++x) {
            row[x] = colour_at(palette, from[x], channel, m->depth);
        }
        if (weighted) {
            tit_weighted_next_row(&w);
        }
        for (uint32_t x = 0; !local && x < to->width; ++x) {
            const int32_t index = from[x];
            const bool is_delta = index < (int32_t)t->deltas;
            const int32_t colour = colour_at(palette, index, channel, m->depth);
            int64_t guess = 0;
            if (weighted || is_delta) {
                const tit_near near = tit_near_at(to, row, x, y);
                int32_t error;
                guess = weighted ? tit_weighted_predict(&w, x, &near, &error) : tit_predict(t->predictor, &near);
            }
            row[x] = is_delta ? (int32_t)(uint32_t)(uint64_t)(guess + colour) : colour;
            if (weighted) {
                tit_weighted_learn(&w, x, row[x]);
            }
        }
    }
    tit_weighted_close(guard, &w);
    return TITELLUS_OK;
}

static titellus_status undo_palette(tit_guard *guard, tit_modular *m, const tit_transform *t) {
    const uint32_t at = t->first + 1U;
    tit_plane indices = m->planes[at];
    for (uint32_t i = 0; i < t->planes; ++i) {
        tit_plane to = indices;
        to.data = NULL;
        to.borrowed = false;
        titellus_status status = tit_plane_reserve(guard, &to, false);
        if (status == TITELLUS_OK && !tit_plane_is_empty(&to)) {
            status = undo_palette_channel(guard, m, t, &indices, i, &to);
        }
        if (status == TITELLUS_OK) {
            status = tit_modular_insert(guard, m, at + 1U + i, to);
        }
        if (status != TITELLUS_OK) {
            tit_guard_free(guard, to.data);
            return status;
        }
    }
    tit_modular_remove(guard, m, at, 1U);
    tit_modular_remove(guard, m, 0U, 1U);
    m->meta -= 1U;
    m->meta += (t->first < m->meta) ? t->planes - 1U : 0U;
    return TITELLUS_OK;
}

/* How much two halves are expected to differ, from the half before and the means here and behind. */
static inline int64_t expected_difference(int64_t before, int64_t mean, int64_t behind) {
    if (before >= mean && mean >= behind) {
        int64_t d = (4 * before - 3 * behind - mean + 6) / 12;
        d = (d - (d & 1) > 2 * (before - mean)) ? 2 * (before - mean) + 1 : d;
        return (d + (d & 1) > 2 * (mean - behind)) ? 2 * (mean - behind) : d;
    }
    if (before <= mean && mean <= behind) {
        int64_t d = (4 * before - 3 * behind - mean - 6) / 12;
        d = (d + (d & 1) < 2 * (before - mean)) ? 2 * (before - mean) - 1 : d;
        return (d - (d & 1) < 2 * (mean - behind)) ? 2 * (mean - behind) : d;
    }
    return 0;
}

/* Gives the two samples that a mean and what was lost beside it stand for. */
static inline void split(int64_t before, int64_t mean, int64_t behind, int64_t lost, int32_t *first, int32_t *second) {
    const int64_t difference = lost + expected_difference(before, mean, behind);
    const int64_t a = mean + difference / 2;
    *first = (int32_t)(uint32_t)(uint64_t)a;
    *second = (int32_t)(uint32_t)(uint64_t)(a - difference);
}

static void unsqueeze_rows(const tit_plane *means, const tit_plane *lost, tit_plane *to) {
    for (uint32_t y = 0; y < to->height; ++y) {
        const int32_t *mean = means->data + (size_t)y * means->stride;
        const int32_t *rest = lost->data + (size_t)y * lost->stride;
        int32_t *row = to->data + (size_t)y * to->stride;
        for (uint32_t x = 0; x < lost->width; ++x) {
            const int32_t before = (x > 0U) ? row[2U * x - 1U] : mean[0];
            const int32_t behind = (x + 1U < means->width) ? mean[x + 1U] : mean[x];
            split(before, mean[x], behind, rest[x], &row[2U * x], &row[2U * x + 1U]);
        }
        if (means->width > lost->width) {
            row[to->width - 1U] = mean[means->width - 1U];
        }
    }
}

static void unsqueeze_columns(const tit_plane *means, const tit_plane *lost, tit_plane *to) {
    for (uint32_t y = 0; y < lost->height; ++y) {
        const int32_t *mean = means->data + (size_t)y * means->stride;
        const int32_t *behind = (y + 1U < means->height) ? mean + means->stride : mean;
        const int32_t *rest = lost->data + (size_t)y * lost->stride;
        int32_t *row = to->data + (size_t)y * 2U * to->stride;
        const int32_t *before = (y > 0U) ? row - to->stride : mean;
        for (uint32_t x = 0; x < to->width; ++x) {
            split(before[x], mean[x], behind[x], rest[x], &row[x], &row[x + to->stride]);
        }
    }
    if (means->height > lost->height) {
        memcpy(to->data + (size_t)(to->height - 1U) * to->stride,
               means->data + (size_t)(means->height - 1U) * means->stride, to->width * sizeof *to->data);
    }
}

static titellus_status undo_squeeze(tit_guard *guard, tit_modular *m, const tit_squeeze *s) {
    const uint32_t behind = s->in_place ? s->first + s->count : m->count - s->count;
    m->meta -= (s->first < m->meta) ? s->count : 0U;
    for (uint32_t i = 0; i < s->count; ++i) {
        tit_plane *means = &m->planes[s->first + i];
        const tit_plane *lost = &m->planes[behind + i];
        tit_plane to = *means;
        to.data = NULL;
        to.borrowed = false;
        if (s->horizontal) {
            to.width += lost->width;
            to.shift_x -= (to.shift_x > 0) ? 1 : 0;
        } else {
            to.height += lost->height;
            to.shift_y -= (to.shift_y > 0) ? 1 : 0;
        }
        const titellus_status status = tit_plane_reserve(guard, &to, false);
        if (status != TITELLUS_OK) {
            return status;
        }
        if (s->horizontal) {
            unsqueeze_rows(means, lost, &to);
        } else {
            unsqueeze_columns(means, lost, &to);
        }
        if (!means->borrowed) {
            tit_guard_free(guard, means->data);
        }
        *means = to;
    }
    tit_modular_remove(guard, m, behind, s->count);
    return TITELLUS_OK;
}

titellus_status tit_transform_undo(tit_guard *guard, tit_modular *m, const tit_transform *t) {
    switch (t->kind) {
    case TIT_TRANSFORM_COLOUR:
        undo_colour(m, t);
        return TITELLUS_OK;
    case TIT_TRANSFORM_PALETTE:
        return undo_palette(guard, m, t);
    case TIT_TRANSFORM_SQUEEZE:
        for (uint32_t i = t->squeeze_count; i-- > 0U;) {
            const titellus_status status = undo_squeeze(guard, m, &t->squeezes[i]);
            if (status != TITELLUS_OK) {
                return status;
            }
        }
        return TITELLUS_OK;
    }
    return TITELLUS_DAMAGED;
}

titellus_status tit_modular_undo(tit_guard *guard, tit_modular *m) {
    for (uint32_t i = m->transform_count; i-- > 0U;) {
        const titellus_status status = tit_transform_undo(guard, m, &m->transforms[i]);
        if (status != TITELLUS_OK) {
            return status;
        }
        tit_transform_close(guard, &m->transforms[i]);
        m->transform_count = i;
    }
    return TITELLUS_OK;
}
