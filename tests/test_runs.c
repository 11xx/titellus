#include <string.h>

#include "check.h"
#include "make_planes.h"
#include "memory.h"
#include "read_modular.h"

/*
 * Planes of numbers with long runs, as grounds of pages are, handed on row by row. Each row has to be right, and to
 * equal the one before it wherever it is said to. Broken streams only have to end.
 */
enum {
    PLANES = 1500,
    MOST_WIDTH = 300,
    MOST_HEIGHT = 80,
    STREAM = 21,
};

/* What rows are compared with. */
typedef struct checker {
    const make_plane *plane; /* or null when anything may come */
    uint32_t rows;
    int32_t last[MOST_WIDTH];
} checker;

static void check_row(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to) {
    checker *c = context;
    if (c->plane == NULL) {
        return;
    }
    const uint32_t width = c->plane->width;
    CHECK(y == c->rows && y < c->plane->height && to <= width);
    CHECK(memcmp(row, c->plane->data + (size_t)y * width, width * sizeof *row) == 0);
    for (uint32_t x = 0; y > 0U && x < width; ++x) {
        CHECK((x >= from && x < to) || row[x] == c->last[x]);
    }
    memcpy(c->last, row, width * sizeof *row);
    c->rows += 1U;
}

/* Rows that go on as the one above does, with new stretches here and there: even ones, slopes and noise. */
static make_plane draw_plane(maker *m) {
    make_plane p = make_plane_new(m, 1U + make_pick(m, MOST_WIDTH), 1U + make_pick(m, MOST_HEIGHT));
    const uint32_t colours = 1U + make_pick(m, 200U);
    const uint32_t calm = 1U + make_pick(m, 12U);
    for (uint32_t y = 0; y < p.height; ++y) {
        int32_t *row = p.data + (size_t)y * p.width;
        if (y > 0U) {
            memcpy(row, row - p.width, p.width * sizeof *row);
        }
        for (uint32_t i = (y == 0U || make_chance(m, calm)) ? 1U + make_pick(m, 5U) : 0U; i > 0U; --i) {
            const uint32_t from = (y == 0U && i == 1U) ? 0U : make_pick(m, p.width);
            const uint32_t end = from + 1U + make_pick(m, p.width - from);
            const int32_t first = (int32_t)make_pick(m, colours);
            const int32_t slope = make_chance(m, 3U) ? (int32_t)make_pick(m, 7U) - 3 : 0;
            const uint32_t noise = make_chance(m, 6U) ? colours : 1U;
            for (uint32_t x = from; x < end; ++x) {
                row[x] = first + (int32_t)(x - from) * slope + (int32_t)make_pick(m, noise);
            }
        }
    }
    return p;
}

static titellus_status read_rows(const uint8_t *data, size_t size, const make_plane *shape, checker *c) {
    tit_guard guard;
    tit_guard_init(&guard, SIZE_MAX, NULL);
    tit_guard_start(&guard, INT64_MAX);
    tit_modular planes;
    tit_modular_open(&planes, 8U);
    tit_in in = tit_in_open(data, size);
    const tit_row_sink sink = {.take = check_row, .context = c};
    titellus_status status =
        tit_modular_insert(&guard, &planes, 0U, (tit_plane){.width = shape->width, .height = shape->height});
    if (status == TITELLUS_OK) {
        status = tit_modular_read_front(&guard, &in, &planes);
    }
    if (status == TITELLUS_OK && planes.count == 1U && planes.transform_count == 0U && !planes.shares_coding) {
        status = tit_modular_read_rows(&guard, &in, &planes, STREAM, NULL, &sink);
    }
    tit_modular_close(&guard, &planes);
    CHECK(guard.used == 0U);
    return status;
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    for (uint32_t seed = 0; seed < PLANES; seed += step) {
        maker m;
        maker_open(&m, seed, 0U);
        const make_plane p = draw_plane(&m);
        make_stream s = {.planes = {.items = {p}, .count = 1U}, .number = STREAM};
        make_stream *const streams[1] = {&s};
        make_transforms(&m, &s, 0U);
        tit_bits w = {0};
        make_codes codes;
        make_put(&m, &w, 0U, 1U); /* the tree is its own */
        make_append(&m, &w, &s.front);
        make_put_tree(&m, &w, streams, 1U, make_chance(&m, 8U) ? MAKE_TREE_NUMBERS : MAKE_TREE_RUNS, &codes);
        make_put_stream(&m, &w, &codes, &s.numbers);
        tit_put(&w, 0U, 32U); /* so that all bits are in whole bytes */
        checker c = {.plane = &p};
        CHECK(read_rows(w.data, w.len, &p, &c) == TITELLUS_OK && c.rows == p.height);
        for (uint32_t i = 0; i < 4U; ++i) {
            c.plane = NULL;
            w.data[make_pick(&m, (uint32_t)w.len)] ^= (uint8_t)(1U << make_pick(&m, 8U));
            (void)read_rows(w.data, w.len, &p, &c);
        }
        tit_drop(w.data);
        tit_drop(s.front.data);
        maker_close(&m);
    }
    return 0;
}
