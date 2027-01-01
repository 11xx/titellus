#include "make_planes.h"

#include <string.h>

#include "memory.h"
#include "read_modular.h"

#include "check.h"

enum {
    MOST_COLOURS = 300,
    COLOUR_ORDERS = 6,
    COLOUR_KINDS = 7,
    MOST_SQUEEZES = 4,
};

static const tit_u32 first_field = {.offset = {0U, 8U, 72U, 1096U}, .bits = {3U, 6U, 10U, 13U}};

make_plane make_plane_new(maker *m, uint32_t width, uint32_t height) {
    make_plane p = {.width = width, .height = height};
    p.data = make_alloc(m, (size_t)width * height, sizeof *p.data);
    return p;
}

make_plane make_plane_cut(maker *m, const make_plane *from, uint32_t left, uint32_t top, uint32_t width,
                          uint32_t height) {
    left = (left < from->width) ? left : from->width;
    top = (top < from->height) ? top : from->height;
    width = (width < from->width - left) ? width : from->width - left;
    height = (height < from->height - top) ? height : from->height - top;
    make_plane p = make_plane_new(m, width, height);
    p.shift_x = from->shift_x;
    p.shift_y = from->shift_y;
    for (uint32_t y = 0; width > 0U && y < height; ++y) {
        memcpy(p.data + (size_t)y * width, from->data + (size_t)(top + y) * from->width + left, width * sizeof *p.data);
    }
    return p;
}

static void insert_plane(make_planes *p, uint32_t at, make_plane plane) {
    CHECK(p->count < MAKE_PLANES);
    memmove(p->items + at + 1U, p->items + at, (p->count - at) * sizeof *p->items);
    p->items[at] = plane;
    p->count += 1U;
}

static void remove_plane(make_planes *p, uint32_t at) {
    p->count -= 1U;
    memmove(p->items + at, p->items + at + 1U, (p->count - at) * sizeof *p->items);
}

static bool is_empty(const make_plane *p) {
    return p->width == 0U || p->height == 0U;
}

static bool are_alike(const make_plane *a, const make_plane *b) {
    return a->width == b->width && a->height == b->height && a->shift_x == b->shift_x && a->shift_y == b->shift_y;
}

/* How many planes from here on have the same shape. */
static uint32_t count_alike(const make_planes *p, uint32_t first) {
    uint32_t n = 1U;
    while (first + n < p->count && are_alike(&p->items[first], &p->items[first + n])) {
        n += 1U;
    }
    return n;
}

static void do_colour(maker *m, make_planes *p, uint32_t first, tit_bits *w) {
    static const tit_u32 type_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    static const uint8_t orders[COLOUR_ORDERS][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {1, 0, 2}, {2, 1, 0}};
    const uint32_t order = make_pick(m, COLOUR_ORDERS);
    const uint32_t kind = make_pick(m, COLOUR_KINDS);
    make_put(m, w, 0U, 2U);
    make_put_u32(m, w, &first_field, first);
    make_put_u32(m, w, &type_field, order * COLOUR_KINDS + kind);
    make_plane sorted[3];
    for (uint32_t i = 0; i < 3U; ++i) {
        sorted[i] = p->items[first + orders[order][i]];
    }
    memcpy(p->items + first, sorted, sizeof sorted);
    for (size_t i = 0; i < (size_t)sorted[0].width * sorted[0].height; ++i) {
        int32_t *a = &sorted[0].data[i];
        int32_t *b = &sorted[1].data[i];
        int32_t *c = &sorted[2].data[i];
        if (kind == COLOUR_KINDS - 1U) {
            const int32_t orange = *a - *c;
            const int32_t rest = *c + (orange >> 1);
            const int32_t green = *b - rest;
            *a = rest + (green >> 1);
            *b = orange;
            *c = green;
        } else {
            *b -= (kind >> 1U == 1U) ? *a : (kind >> 1U == 2U) ? (*a + *c) >> 1 : 0;
            *c -= ((kind & 1U) != 0U) ? *a : 0;
        }
    }
}

typedef struct palette_plan {
    uint32_t first;
    uint32_t planes;
    uint32_t deltas;
    uint32_t colours; /* with the deltas, which come first */
    uint32_t most;
    tit_predictor predictor;
    int32_t *guesses; /* for each plane and sample */
    int32_t *table; /* for each plane and colour */
} palette_plan;

static tit_near near_at(const make_plane *p, uint32_t x, uint32_t y) {
    const tit_plane view = {.data = p->data, .width = p->width, .height = p->height, .stride = p->width};
    return tit_near_at(&view, p->data + (size_t)y * p->width, x, y);
}

static void guess_all(maker *m, const make_plane *p, tit_predictor predictor, const tit_weights *weights,
                      int32_t *guesses) {
    tit_weighted w;
    const bool weighted = predictor == TIT_PREDICT_WEIGHTED;
    CHECK(tit_weighted_open(&m->guard, weights, p->width, &w) == TITELLUS_OK);
    for (uint32_t y = 0; y < p->height; ++y) {
        tit_weighted_next_row(&w);
        for (uint32_t x = 0; x < p->width; ++x) {
            const tit_near near = near_at(p, x, y);
            const size_t at = (size_t)y * p->width + x;
            int32_t error;
            if (weighted) {
                guesses[at] = (int32_t)tit_weighted_predict(&w, x, &near, &error);
                tit_weighted_learn(&w, x, p->data[at]);
            } else {
                guesses[at] = (int32_t)tit_predict(predictor, &near);
            }
        }
    }
    tit_weighted_close(&m->guard, &w);
}

static uint32_t find_colour(const palette_plan *plan, uint32_t from, uint32_t to, const int32_t *colour) {
    for (uint32_t i = from; i < to; ++i) {
        uint32_t k = 0;
        while (k < plan->planes && plan->table[(size_t)k * plan->most + i] == colour[k]) {
            k += 1U;
        }
        if (k == plan->planes) {
            return i;
        }
    }
    return UINT32_MAX;
}

static void add_colour(palette_plan *plan, const int32_t *colour) {
    for (uint32_t k = 0; k < plan->planes; ++k) {
        plan->table[(size_t)k * plan->most + plan->colours] = colour[k];
    }
    plan->colours += 1U;
}

/* Numbers all samples; false when there are too many colours. */
static bool number_colours(maker *m, palette_plan *plan, const make_plane *p, make_plane *numbers) {
    const size_t samples = (size_t)p->width * p->height;
    int32_t colour[MAKE_PLANES];
    int32_t delta[MAKE_PLANES];
    for (uint32_t i = 0; i < plan->deltas; ++i) {
        const size_t at = make_pick(m, (uint32_t)samples);
        for (uint32_t k = 0; k < plan->planes; ++k) {
            delta[k] = p[k].data[at] - plan->guesses[k * samples + at];
        }
        add_colour(plan, delta);
    }
    uint32_t last = UINT32_MAX;
    for (size_t at = 0; at < samples; ++at) {
        for (uint32_t k = 0; k < plan->planes; ++k) {
            colour[k] = p[k].data[at];
            delta[k] = colour[k] - plan->guesses[k * samples + at];
        }
        uint32_t found = find_colour(plan, 0U, plan->deltas, delta);
        if (found == UINT32_MAX && last != UINT32_MAX) {
            found = find_colour(plan, last, last + 1U, colour);
        }
        found = (found == UINT32_MAX) ? find_colour(plan, plan->deltas, plan->colours, colour) : found;
        if (found == UINT32_MAX) {
            if (plan->colours == plan->most) {
                return false;
            }
            found = plan->colours;
            add_colour(plan, colour);
        }
        last = (found >= plan->deltas) ? found : last;
        numbers->data[at] = (int32_t)found;
    }
    return true;
}

static bool do_palette(maker *m, make_planes *p, uint32_t first, uint32_t planes, const tit_weights *weights,
                       bool is_plain, tit_bits *w) {
    static const tit_u32 planes_field = {.offset = {1U, 3U, 4U, 1U}, .bits = {0U, 0U, 0U, 13U}};
    static const tit_u32 colours_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    static const tit_u32 deltas_field = {.offset = {0U, 1U, 257U, 1281U}, .bits = {0U, 8U, 10U, 16U}};
    palette_plan plan = {.first = first, .planes = planes, .most = MOST_COLOURS};
    make_plane *from = &p->items[first];
    const size_t samples = (size_t)from->width * from->height;
    plan.deltas = (is_plain || make_chance(m, 2U)) ? 0U : make_pick(m, 12U);
    plan.predictor = (tit_predictor)make_pick(m, TIT_PREDICTORS);
    if (is_plain || (plan.deltas == 0U && !make_chance(m, 6U))) {
        plan.predictor = TIT_PREDICT_ZERO; /* only such palettes can be undone group by group */
    }
    plan.guesses = make_alloc(m, samples * planes, sizeof *plan.guesses);
    plan.table = make_alloc(m, (size_t)plan.most * planes, sizeof *plan.table);
    for (uint32_t k = 0; k < planes && plan.deltas > 0U; ++k) {
        guess_all(m, &from[k], plan.predictor, weights, plan.guesses + k * samples);
    }
    make_plane numbers = make_plane_new(m, from->width, from->height);
    numbers.shift_x = from->shift_x;
    numbers.shift_y = from->shift_y;
    if (!number_colours(m, &plan, from, &numbers)) {
        return false;
    }
    make_plane palette = make_plane_new(m, plan.colours, planes);
    palette.shift_x = palette.shift_y = -1;
    for (uint32_t k = 0; k < planes; ++k) {
        memcpy(palette.data + (size_t)k * plan.colours, plan.table + (size_t)k * plan.most,
               plan.colours * sizeof *plan.table);
    }
    for (uint32_t k = 1; k < planes; ++k) {
        remove_plane(p, first + 1U);
    }
    p->items[first] = numbers;
    insert_plane(p, 0U, palette);
    p->meta += 1U;
    make_put(m, w, 1U, 2U);
    make_put_u32(m, w, &first_field, first);
    make_put_u32(m, w, &planes_field, planes);
    make_put_u32(m, w, &colours_field, plan.colours - plan.deltas);
    make_put_u32(m, w, &deltas_field, plan.deltas);
    make_put(m, w, (uint32_t)plan.predictor, 4U);
    return true;
}

/* The difference of two halves that their surroundings suggest. */
static int32_t suggested(int32_t before, int32_t mean, int32_t behind) {
    const bool falls = before >= mean && mean >= behind;
    if (!falls && !(before <= mean && mean <= behind)) {
        return 0;
    }
    const int32_t sign = falls ? 1 : -1;
    const int32_t to_before = 2 * sign * (before - mean);
    const int32_t to_behind = 2 * sign * (mean - behind);
    int32_t d = (sign * (4 * before - 3 * behind - mean) + 6) / 12;
    d = (d - d % 2 > to_before) ? to_before + 1 : d;
    d = (d + d % 2 > to_behind) ? to_behind : d;
    return sign * d;
}

/* Halves one side of a plane. step leads to the next sample along that side, and line from one line to the next. */
static void squeeze_plane(maker *m, make_plane *p, bool horizontal, make_plane *lost) {
    const uint32_t side = horizontal ? p->width : p->height;
    const uint32_t lines = horizontal ? p->height : p->width;
    const uint32_t few = side / 2U;
    const uint32_t many = side - few;
    make_plane mean = horizontal ? make_plane_new(m, many, lines) : make_plane_new(m, lines, many);
    *lost = horizontal ? make_plane_new(m, few, lines) : make_plane_new(m, lines, few);
    const size_t step = horizontal ? 1U : p->width;
    /* The shifts of palettes stay below zero. */
    mean.shift_x = lost->shift_x = p->shift_x + ((horizontal && p->shift_x >= 0) ? 1 : 0);
    mean.shift_y = lost->shift_y = p->shift_y + ((!horizontal && p->shift_y >= 0) ? 1 : 0);
    for (uint32_t line = 0; line < lines; ++line) {
        const int32_t *from = p->data + (horizontal ? (size_t)line * p->width : line);
        int32_t *means = mean.data + (horizontal ? (size_t)line * many : line);
        int32_t *rest = lost->data + (horizontal ? (size_t)line * few : line);
        for (uint32_t i = 0; i < many; ++i) {
            const int32_t a = from[2U * i * step];
            means[i * step] = (i < few) ? a - (a - from[(2U * i + 1U) * step]) / 2 : a;
        }
        for (uint32_t i = 0; i < few; ++i) {
            const int32_t here = means[i * step];
            const int32_t before = (i > 0U) ? from[(2U * i - 1U) * step] : here;
            const int32_t behind = (i + 1U < many) ? means[(i + 1U) * step] : here;
            rest[i * step] = from[2U * i * step] - from[(2U * i + 1U) * step] - suggested(before, here, behind);
        }
    }
    *p = mean;
}

static void squeeze_planes(maker *m, make_planes *p, uint32_t first, uint32_t count, bool horizontal, bool in_place) {
    const uint32_t behind = in_place ? first + count : p->count;
    for (uint32_t i = 0; i < count; ++i) {
        make_plane lost;
        squeeze_plane(m, &p->items[first + i], horizontal, &lost);
        insert_plane(p, behind + i, lost);
    }
}

static void do_default_squeeze(maker *m, make_planes *p) {
    uint32_t w = p->items[p->meta].width;
    uint32_t h = p->items[p->meta].height;
    const uint32_t count = p->count - p->meta;
    if (count > 2U && p->items[p->meta + 1U].width == w && p->items[p->meta + 1U].height == h) {
        squeeze_planes(m, p, p->meta + 1U, 2U, true, false);
        squeeze_planes(m, p, p->meta + 1U, 2U, false, false);
    }
    for (bool horizontal = w > h; w > 8U || h > 8U; horizontal = !horizontal) {
        uint32_t *side = horizontal ? &w : &h;
        if (*side > 8U) {
            squeeze_planes(m, p, p->meta, count, horizontal, true);
            *side = (*side + 1U) / 2U;
        }
    }
}

static bool do_squeeze(maker *m, make_planes *p, tit_bits *w) {
    static const tit_u32 list_field = {.offset = {0U, 1U, 9U, 41U}, .bits = {0U, 4U, 6U, 8U}};
    static const tit_u32 planes_field = {.offset = {1U, 2U, 3U, 4U}, .bits = {0U, 0U, 0U, 4U}};
    const uint32_t planes = p->count - p->meta;
    if (planes <= 3U && count_alike(p, p->meta) == planes && make_chance(m, 2U)) {
        make_put(m, w, 2U, 2U);
        make_put_u32(m, w, &list_field, 0U);
        do_default_squeeze(m, p);
        return true;
    }
    if (planes > MAKE_PLANES / 8U) {
        return false;
    }
    const uint32_t steps = 1U + make_pick(m, MOST_SQUEEZES);
    make_put(m, w, 2U, 2U);
    make_put_u32(m, w, &list_field, steps);
    for (uint32_t i = 0; i < steps; ++i) {
        uint32_t first = p->meta + make_pick(m, (p->count - p->meta < 5U) ? p->count - p->meta : 5U);
        first = is_empty(&p->items[first]) ? p->meta : first; /* the first plane always has samples */
        uint32_t count = 0;
        while (count < 4U && first + count < p->count && !is_empty(&p->items[first + count])) {
            count += 1U;
        }
        count = 1U + make_pick(m, count);
        const bool is_palette = p->meta > 0U && make_chance(m, 5U);
        if (is_palette) {
            first = make_pick(m, p->meta);
            first = is_empty(&p->items[first]) ? 0U : first; /* the first one always has samples */
            count = 1U;
        }
        const bool horizontal = make_chance(m, 2U);
        const bool in_place = is_palette || make_chance(m, 2U);
        make_put(m, w, horizontal ? 1U : 0U, 1U);
        make_put(m, w, in_place ? 1U : 0U, 1U);
        make_put_u32(m, w, &first_field, first);
        make_put_u32(m, w, &planes_field, count);
        squeeze_planes(m, p, first, count, horizontal, in_place);
        p->meta += is_palette ? 1U : 0U;
    }
    return true;
}

static bool do_transform(maker *m, make_stream *s, tit_bits *w) {
    make_planes *p = &s->planes;
    const uint32_t first = p->meta + make_pick(m, p->count - p->meta);
    const uint32_t alike = count_alike(p, first);
    for (uint32_t i = p->meta; i < p->count; ++i) {
        if (is_empty(&p->items[i])) {
            return false;
        }
    }
    switch (make_pick(m, 4U)) {
    case 0:
        return do_squeeze(m, p, w);
    case 1:
    case 2:
        return do_palette(m, p, first, 1U + make_pick(m, alike), &s->weights, false, w);
    default:
        if (alike < 3U) {
            return false;
        }
        do_colour(m, p, first, w);
        return true;
    }
}

static void pick_weights(maker *m, tit_bits *w, tit_weights *weights) {
    tit_bits own = {0};
    CHECK(tit_bits_reserve(&own, 64U));
    if (!make_chance(m, 3U)) {
        tit_put(&own, 1U, 1U);
    } else {
        tit_put(&own, 0U, 1U);
        for (uint32_t i = 0; i < 7U; ++i) {
            tit_put(&own, make_pick(m, 32U), 5U);
        }
        for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
            tit_put(&own, make_pick(m, 16U), 4U);
        }
    }
    make_append(m, w, &own);
    tit_put(&own, 0U, 32U);
    tit_in in = tit_in_open(own.data, own.len);
    tit_weights_read(&in, weights);
    tit_drop(own.data);
}

void make_photo_front(maker *m, make_stream *s, bool may_change_colours) {
    static const uint8_t shares[7] = {4, 4, 4, 4, 4, 8, 20};
    tit_bits *w = &s->front;
    const uint32_t start = w->count;
    CHECK(w->len == 0U && start == 0U);
    make_put(m, w, 0U, 1U);
    for (uint32_t i = 0; i < 7U; ++i) {
        make_put(m, w, shares[i], 5U);
    }
    for (uint32_t i = 0; i < TIT_GUESSES; ++i) {
        make_put(m, w, 8U, 4U);
    }
    s->weights = (tit_weights){.up_share = 4, .left_share = 4, .mixed_shares = {4, 4, 4, 8, 20}, .most = {8, 8, 8, 8}};
    const bool changes = may_change_colours && s->planes.count >= 3U && make_chance(m, 2U);
    make_put_u32(m, w, &(tit_u32){.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 8U}}, changes ? 1U : 0U);
    if (changes) {
        do_colour(m, &s->planes, 0U, w);
    }
}

static const tit_u32 count_field = {.offset = {0U, 1U, 2U, 18U}, .bits = {0U, 0U, 4U, 8U}};

bool make_palette(maker *m, make_stream *s) {
    tit_bits list = {0};
    const bool done = do_palette(m, &s->planes, 0U, s->planes.count, &s->weights, true, &list);
    if (done) {
        pick_weights(m, &s->front, &s->weights);
        make_put_u32(m, &s->front, &count_field, 1U);
        make_append(m, &s->front, &list);
    }
    tit_drop(list.data);
    return done;
}

void make_transforms(maker *m, make_stream *s, uint32_t most) {
    pick_weights(m, &s->front, &s->weights);
    tit_bits list = {0};
    uint32_t count = 0;
    for (uint32_t i = 0; i < most && s->planes.count > s->planes.meta; ++i) {
        count += do_transform(m, s, &list) ? 1U : 0U;
    }
    make_put_u32(m, &s->front, &count_field, count);
    if (list.data != NULL) {
        make_append(m, &s->front, &list);
    }
    tit_drop(list.data);
    s->is_empty = true;
    for (uint32_t i = 0; i < s->planes.count; ++i) {
        s->is_empty = s->is_empty && is_empty(&s->planes.items[i]);
    }
}

/* Whether a question can still be answered both ways, after those that lead to it. */
static bool is_open_question(const make_tree *t, uint32_t node, int16_t property, int32_t value) {
    for (uint32_t i = node; i != 0U; i = t->parents[i]) {
        const tit_read_node *above = &t->nodes[t->parents[i]];
        if (above->property == property && ((above->next == i) ? value <= above->value : value >= above->value)) {
            return false;
        }
    }
    return true;
}

static int32_t pick_threshold(maker *m, int16_t property) {
    switch (property) {
    case TIT_CHANNEL:
        return (int32_t)make_pick(m, 4U);
    case TIT_STREAM:
        return (int32_t)make_pick(m, 40U);
    case TIT_ROW:
    case TIT_COLUMN:
        return (int32_t)make_pick(m, 90U);
    case TIT_WEIGHTED_ERROR:
        return (int32_t)make_pick(m, 200U) - 100;
    default:
        return make_chance(m, 3U) ? 0 : (int32_t)make_pick(m, 60U) - 20;
    }
}

/* A tree with hundreds of leaves, which may ask for all that there is or only for some of it. */
static void pick_learned_tree(maker *m, bool is_large, make_tree *t) {
    static const uint32_t most_nodes[4] = {40U, 127U, 500U, MAKE_SOME_NODES - 2U};
    const uint32_t most = is_large ? (uint32_t)MAKE_NODES : 3U + make_pick(m, most_nodes[make_pick(m, 4U)]);
    const uint32_t earlier = make_pick(m, 4U);
    const uint32_t predictors = make_chance(m, 8U) ? TIT_PREDICTORS : TIT_PREDICT_GRADIENT + 1U;
    const bool asks_little = make_chance(m, 3U); /* of the sample to the left, only how far it is from its upper one */
    const bool asks_streams = make_chance(m, 6U);
    const uint32_t properties = TIT_PLAIN_PROPERTIES + earlier * TIT_BEFORE_PROPERTIES;
    t->is_plain = true;
    t->count = 1U;
    t->leaves = 0;
    for (uint32_t i = 0; i < t->count; ++i) {
        int16_t property = (int16_t)make_pick(m, properties);
        if (asks_little && (property == TIT_OUTER_SLOPE || property == TIT_LEFT || property == TIT_LEFT_SIZE ||
                            property == TIT_LEFT_LESS_GUESS)) {
            property = TIT_LEFT_SLOPE;
        }
        property = (property == TIT_STREAM && !asks_streams) ? TIT_CHANNEL : property;
        property = (property == TIT_WEIGHTED_ERROR && predictors < TIT_PREDICTORS) ? TIT_UP_SLOPE : property;
        int32_t value = pick_threshold(m, property);
        if (is_large && property >= TIT_UP) { /* many limits, which take large tables */
            value = (int32_t)make_pick(m, 950U) - 475;
        }
        if (make_chance(m, 30U)) { /* a question that all samples answer alike, about what may not be asked else */
            static const int16_t asked[4] = {TIT_LEFT_SIZE, TIT_LEFT, TIT_ROW, TIT_COLUMN};
            static const int32_t values[4] = {-5, 5000, INT32_MAX, INT32_MAX};
            const uint32_t which = make_pick(m, 4U);
            property = asked[which];
            value = values[which];
        }
        if (t->count + 2U <= most && is_open_question(t, i, property, value)) {
            t->nodes[i] = (tit_read_node){.property = property, .value = value, .next = t->count};
            t->parents[t->count] = t->parents[t->count + 1U] = i;
            t->count += 2U;
            continue;
        }
        t->twins[t->leaves] = t->leaves;
        t->nodes[i] = (tit_read_node){
            .property = TIT_READ_LEAF,
            .next = t->leaves++,
            .value = (!is_large && make_chance(m, 4U)) ? (int32_t)make_pick(m, 21U) - 10 : 0,
            .predictor = (uint8_t)make_pick(m, predictors),
        };
    }
}

static void pick_tree(maker *m, make_tree_style style, make_tree *t) {
    if (style == MAKE_TREE_LEARNED || style == MAKE_TREE_LARGE) {
        pick_learned_tree(m, style == MAKE_TREE_LARGE, t);
        return;
    }
    if (style != MAKE_TREE_ANY && make_writer_tree(m, style, t)) {
        return;
    }
    const bool is_learned = make_chance(m, 4U); /* many leaves, none of which multiplies */
    const uint32_t most = 1U + 2U * make_pick(m, is_learned ? 240U : make_chance(m, 2U) ? 4U : 48U);
    const uint32_t earlier = make_chance(m, 3U) ? 1U + make_pick(m, 3U) : 0U;
    /* Trees that only choose codes, as writers of text and drawings like them. */
    const bool is_plain = make_chance(m, 3U);
    const tit_predictor only = make_chance(m, 2U) ? TIT_PREDICT_SELECT : TIT_PREDICT_GRADIENT;
    t->is_plain = is_plain || is_learned;
    t->count = 1U;
    t->leaves = 0;
    for (uint32_t i = 0; i < t->count; ++i) {
        const uint32_t properties = TIT_PLAIN_PROPERTIES + earlier * TIT_BEFORE_PROPERTIES;
        const int16_t property = (int16_t)make_pick(m, properties);
        const int32_t value = pick_threshold(m, property);
        if (t->count + 2U <= most && is_open_question(t, i, property, value)) {
            t->nodes[i] = (tit_read_node){.property = property, .value = value, .next = t->count};
            t->parents[t->count] = t->parents[t->count + 1U] = i;
            t->count += 2U;
            continue;
        }
        t->twins[t->leaves] = t->leaves;
        t->nodes[i] = (tit_read_node){
            .property = TIT_READ_LEAF,
            .next = t->leaves++,
            .value = (!is_plain && make_chance(m, 4U)) ? (int32_t)make_pick(m, 21U) - 10 : 0,
            .predictor = is_plain ? (uint8_t)only : (uint8_t)make_pick(m, TIT_PREDICTORS),
        };
    }
}

static void set_properties(const make_planes *planes, uint32_t plane, uint32_t x, uint32_t y, int32_t *p) {
    const make_plane *here = &planes->items[plane];
    const tit_near n = near_at(here, x, y);
    int32_t before = 0;
    if (x > 0U) {
        const tit_near b = near_at(here, x - 1U, y);
        before = (int32_t)(b.left + b.up - b.up_left);
    }
    const int32_t values[TIT_WEIGHTED_ERROR] = {
        [TIT_CHANNEL] = p[TIT_CHANNEL],
        [TIT_STREAM] = p[TIT_STREAM],
        [TIT_ROW] = (int32_t)y,
        [TIT_COLUMN] = (int32_t)x,
        [TIT_UP_SIZE] = (int32_t)((n.up < 0) ? -n.up : n.up),
        [TIT_LEFT_SIZE] = (int32_t)((n.left < 0) ? -n.left : n.left),
        [TIT_UP] = (int32_t)n.up,
        [TIT_LEFT] = (int32_t)n.left,
        [TIT_LEFT_LESS_GUESS] = (int32_t)n.left - before,
        [TIT_GRADIENT] = (int32_t)(n.left + n.up - n.up_left),
        [TIT_LEFT_SLOPE] = (int32_t)(n.left - n.up_left),
        [TIT_UP_SLOPE] = (int32_t)(n.up_left - n.up),
        [TIT_RIGHT_SLOPE] = (int32_t)(n.up - n.up_right),
        [TIT_UPPER_SLOPE] = (int32_t)(n.up - n.up_up),
        [TIT_OUTER_SLOPE] = (int32_t)(n.left - n.left_left),
    };
    memcpy(p, values, sizeof values);
    uint32_t next = TIT_BEFORE;
    for (uint32_t i = plane; i-- > 0U && next < TIT_BEFORE + 3U * TIT_BEFORE_PROPERTIES;) {
        const make_plane *other = &planes->items[i];
        if (!are_alike(other, here)) {
            continue;
        }
        const int32_t v = other->data[(size_t)y * other->width + x];
        tit_near o = near_at(other, x, y);
        o.left = (x > 0U) ? o.left : 0; /* here the edge counts as zero */
        o.up = (y > 0U) ? o.up : o.left;
        o.up_left = (x > 0U && y > 0U) ? o.up_left : o.left;
        const int32_t off = v - (int32_t)tit_predict(TIT_PREDICT_GRADIENT, &o);
        p[next++] = (v < 0) ? -v : v;
        p[next++] = v;
        p[next++] = (off < 0) ? -off : off;
        p[next++] = off;
    }
}

/* Lists what is left of each sample, with its leaf as the context. */
static void walk_stream(maker *m, make_stream *s, const make_tree *t) {
    bool weighted = false;
    for (uint32_t i = 0; i < t->count; ++i) {
        const tit_read_node *n = &t->nodes[i];
        weighted = weighted || n->property == TIT_WEIGHTED_ERROR ||
                   (n->property == TIT_READ_LEAF && n->predictor == (uint8_t)TIT_PREDICT_WEIGHTED);
    }
    s->numbers = (make_numbers){0};
    for (uint32_t i = 0; i < s->planes.count; ++i) {
        const make_plane *p = &s->planes.items[i];
        if (is_empty(p)) {
            continue;
        }
        s->numbers.width = (p->width > s->numbers.width) ? p->width : s->numbers.width;
        tit_weighted w;
        CHECK(tit_weighted_open(&m->guard, &s->weights, p->width, &w) == TITELLUS_OK);
        for (uint32_t y = 0; y < p->height; ++y) {
            tit_weighted_next_row(&w);
            for (uint32_t x = 0; x < p->width; ++x) {
                int32_t properties[TIT_BEFORE + 3 * TIT_BEFORE_PROPERTIES] = {(int32_t)i, (int32_t)s->number};
                set_properties(&s->planes, i, x, y, properties);
                const tit_near near = near_at(p, x, y);
                int64_t guess = 0;
                if (weighted) {
                    guess = tit_weighted_predict(&w, x, &near, &properties[TIT_WEIGHTED_ERROR]);
                }
                const tit_read_node *leaf = tit_tree_walk(t->nodes, properties);
                if (leaf->predictor != (uint8_t)TIT_PREDICT_WEIGHTED) {
                    guess = tit_predict((tit_predictor)leaf->predictor, &near);
                }
                const int32_t sample = p->data[(size_t)y * p->width + x];
                make_add(m, &s->numbers, leaf->next, (uint32_t)(sample - (int32_t)guess - leaf->value));
                if (weighted) {
                    tit_weighted_learn(&w, x, sample);
                }
            }
        }
        tit_weighted_close(&m->guard, &w);
    }
}

static uint32_t common_divisor(uint32_t a, uint32_t b) {
    while (b != 0U) {
        const uint32_t rest = a % b;
        a = b;
        b = rest;
    }
    return a;
}

/* Some leaves multiply their numbers, where all of them allow it. */
static void pick_multipliers(maker *m, make_tree *t, make_stream *const *streams, uint32_t count) {
    uint32_t common[MAKE_NODES] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        const make_numbers *list = &streams[i]->numbers;
        for (uint32_t k = 0; k < list->count; ++k) {
            const int32_t v = (int32_t)list->items[k].value;
            uint32_t *to = &common[list->items[k].context];
            *to = common_divisor((v < 0) ? 0U - (uint32_t)v : (uint32_t)v, *to);
        }
    }
    for (uint32_t i = 0; i < t->leaves; ++i) {
        common[i] = (common[i] == 0U) ? 1U + make_pick(m, 9U) : make_chance(m, 2U) ? 1U : common[i];
        common[i] = (t->is_plain || common[i] > INT16_MAX) ? 1U : common[i];
    }
    for (uint32_t i = 0; i < t->count; ++i) {
        t->nodes[i].multiplier = (t->nodes[i].property == TIT_READ_LEAF) ? common[t->nodes[i].next] : 0U;
    }
    for (uint32_t i = 0; i < count; ++i) {
        make_numbers *list = &streams[i]->numbers;
        for (uint32_t k = 0; k < list->count; ++k) {
            make_number *n = &list->items[k];
            n->value = tit_pack_signed((int32_t)n->value / (int32_t)common[n->context]);
        }
    }
}

static void put_nodes(maker *m, tit_bits *w, const make_tree *t) {
    make_numbers list = {0};
    for (uint32_t i = 0; i < t->count; ++i) {
        const tit_read_node *n = &t->nodes[i];
        make_add(m, &list, 1U, (uint32_t)(n->property + 1));
        if (n->property != TIT_READ_LEAF) {
            make_add(m, &list, 0U, tit_pack_signed(n->value));
            continue;
        }
        const uint32_t shift = make_pick(m, (uint32_t)__builtin_ctz(n->multiplier) + 1U);
        make_add(m, &list, 2U, n->predictor);
        make_add(m, &list, 3U, tit_pack_signed(n->value));
        make_add(m, &list, 4U, shift);
        make_add(m, &list, 5U, (n->multiplier >> shift) - 1U);
    }
    make_put_numbers(m, w, &list, 6U);
}

void make_put_tree(maker *m, tit_bits *w, make_stream *const *streams, uint32_t count, make_tree_style style,
                   make_codes *codes) {
    make_tree tree;
    pick_tree(m, style, &tree);
    for (uint32_t i = 0; i < count; ++i) {
        walk_stream(m, streams[i], &tree);
    }
    pick_multipliers(m, &tree, streams, count);
    put_nodes(m, w, &tree);
    make_numbers **lists = make_alloc(m, count, sizeof(make_numbers *));
    for (uint32_t i = 0; i < count; ++i) {
        lists[i] = &streams[i]->numbers;
    }
    const bool is_photo = style == MAKE_TREE_PHOTO || style == MAKE_TREE_SLOPES || style >= MAKE_TREE_LEARNED;
    const make_rules rules = {
        .twins = tree.twins,
        .suits_lanes = is_photo || style == MAKE_TREE_RUNS || (style == MAKE_TREE_NUMBERS && !make_chance(m, 4U)),
        .low_bits = (style == MAKE_TREE_NUMBERS || style == MAKE_TREE_LEARNED) ? make_pick(m, 2U) : 0U,
        .has_no_copies = is_photo,
        .repeats_last = style == MAKE_TREE_RUNS,
        .suits_levels = style == MAKE_TREE_LEVELS,
    };
    make_put_codes(m, w, lists, count, tree.leaves, &rules, codes);
}

void make_put_planes(maker *m, tit_bits *w, make_stream *s, const make_codes *codes) {
    make_codes own;
    make_put(m, w, s->shares_tree ? 1U : 0U, 1U);
    make_append(m, w, &s->front);
    if (s->is_empty) {
        return;
    }
    if (!s->shares_tree) {
        make_put_tree(m, w, &s, 1U, make_chance(m, 3U) ? MAKE_TREE_NUMBERS : MAKE_TREE_ANY, &own);
        codes = &own;
    }
    make_put_stream(m, w, codes, &s->numbers);
}
