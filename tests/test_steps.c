#include <stdlib.h>

#include "check.h"
#include "steps.h"
#include "titellus.h"

/*
 * Two frames of random steps, of which the last one is added to the one before it, read back in all layouts and in
 * parts. Where a sum is more than 255, that is what is shown.
 */
enum {
    PICTURES = 60,
    MOST_SIDE = 1100,
    BAND_ROWS = 100,
    COLOURS = 40,
    CHANNELS = 4,
};

typedef struct layer {
    uint32_t *numbers; /* one for each pixel */
    int32_t palette[CHANNELS * COLOURS];
    tit_indexed_code code;
} layer;

static uint32_t next(uint32_t *random) {
    *random = *random * 1664525U + 1013904223U;
    return *random >> 8U;
}

/* Rows that are mostly like the one above, with a step here and there. */
static void draw_layer(layer *l, uint32_t *random, uint32_t width, uint32_t height, int32_t most) {
    l->numbers = malloc((size_t)width * height * sizeof *l->numbers);
    CHECK(l->numbers != NULL);
    for (uint32_t i = 0; i < CHANNELS * COLOURS; ++i) {
        l->palette[i] = (int16_t)(next(random) % (uint32_t)(most + 1));
    }
    const uint32_t steps = 1U + next(random) % 60U;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *row = l->numbers + (size_t)y * width;
        const uint32_t *above = (y > 0U) ? row - width : row;
        const bool is_new = y == 0U || next(random) % 8U == 0U;
        uint32_t number = next(random) % COLOURS;
        for (uint32_t x = 0; x < width; ++x) {
            number = (next(random) % width < steps) ? next(random) % COLOURS : number;
            row[x] = is_new ? number : above[x];
        }
    }
}

static void code_layer(layer *l, tit_pool *pool, tit_frame_kind kind, uint32_t width, uint32_t height) {
    tit_step_rows bands[MOST_SIDE / BAND_ROWS + 1];
    for (uint32_t top = 0; top < height; top += BAND_ROWS) {
        const uint32_t rows = (height - top < BAND_ROWS) ? height - top : BAND_ROWS;
        tit_step *steps = tit_new((size_t)rows * width * sizeof *steps);
        uint32_t *ends = tit_new(rows * sizeof *ends);
        CHECK(steps != NULL && ends != NULL);
        uint32_t count = 0;
        for (uint32_t y = 0; y < rows; ++y) {
            const uint32_t *row = l->numbers + (size_t)(top + y) * width;
            for (uint32_t x = 0; x < width; ++x) {
                if (x == 0U || row[x] != row[x - 1U]) {
                    steps[count++] = (tit_step){.x = x, .colour = row[x]};
                }
            }
            ends[y] = count;
        }
        bands[top / BAND_ROWS] = (tit_step_rows){.steps = steps, .ends = ends};
    }
    const tit_stepped stepped = {
        .frame = {.kind = kind, .width = width, .height = height, .group_dim = TIT_STEPS_GROUP, .has_alpha = true},
        .bands = bands,
        .band_rows = BAND_ROWS,
        .palette = l->palette,
        .colours = COLOURS,
        .channels = CHANNELS,
        .has_slopes = kind == TIT_FRAME_ALPHA,
    };
    CHECK(tit_code_steps(&l->code, pool, &stepped) && l->code.fits);
}

static uint8_t shown(const layer *layers, uint32_t pixel, uint32_t channel) {
    const int32_t sum = layers[0].palette[channel * COLOURS + layers[0].numbers[pixel]] +
                        layers[1].palette[channel * COLOURS + layers[1].numbers[pixel]];
    return (uint8_t)((sum > UINT8_MAX) ? UINT8_MAX : sum);
}

static void check_part(titellus_reader *reader, const layer *layers, uint32_t width, titellus_rectangle r,
                       titellus_layout layout) {
    const uint32_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
    const bool is_bgr = layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
    const bool has_alpha = layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
    uint8_t *pixels = malloc((size_t)r.width * r.height * bytes);
    CHECK(pixels != NULL);
    CHECK(titellus_reader_read(reader, r, layout, pixels, (size_t)r.width * bytes) == TITELLUS_OK);
    for (uint32_t i = 0; i < r.width * r.height * bytes; ++i) {
        const uint32_t pixel = (r.top + i / bytes / r.width) * width + r.left + i / bytes % r.width;
        const uint32_t at = i % bytes;
        const uint32_t channel = (is_bgr && at < 3U) ? 2U - at : at;
        CHECK(pixels[i] == ((at == 3U && !has_alpha) ? UINT8_MAX : shown(layers, pixel, channel)));
    }
    free(pixels);
}

static void check_picture(uint32_t seed) {
    uint32_t random = seed;
    const uint32_t width = 1U + next(&random) % MOST_SIDE;
    const uint32_t height = 1U + next(&random) % MOST_SIDE;
    const int32_t most = (seed % 4U == 0U) ? 200 : 127; /* the first gives sums that are too large */
    layer layers[2];
    tit_pool *pool = tit_pool_open(2U, 2U, NULL);
    CHECK(pool != NULL);
    draw_layer(&layers[0], &random, width, height, most);
    draw_layer(&layers[1], &random, width, height, most);
    code_layer(&layers[0], pool, TIT_FRAME_ALPHA, width, height);
    code_layer(&layers[1], pool, TIT_FRAME_ON_ALPHA, width, height);
    tit_file frames = {0};
    tit_file parts = {0};
    tit_bits header = {0};
    size_t size = 0;
    CHECK(tit_add_indexed(&frames, &layers[0].code, NULL) && tit_add_indexed(&frames, &layers[1].code, NULL));
    const tit_format format = tit_usual_format(true);
    CHECK(tit_put_file_header(&header, pool, width, height, &format, &frames) && tit_add_bits(&parts, &header));
    CHECK(tit_add_parts(&parts, frames.parts, frames.count));
    uint8_t *file = tit_join_file(pool, &parts, &size);
    CHECK(file != NULL);
    const titellus_options options = {.threads = 1U + seed % 3U};
    titellus_reader *reader;
    CHECK(titellus_reader_open(file, size, &options, &reader) == TITELLUS_OK);
    for (uint32_t i = 0; i < 5U; ++i) {
        titellus_rectangle r = {.width = width, .height = height};
        if (i > 0U) {
            r.left = next(&random) % width;
            r.top = next(&random) % height;
            r.width = 1U + next(&random) % (width - r.left);
            r.height = 1U + next(&random) % (height - r.top);
        }
        check_part(reader, layers, width, r, (titellus_layout)((seed + i) % 5U));
    }
    titellus_reader_close(reader);
    titellus_free(file);
    tit_pool_close(pool);
    free(layers[0].numbers);
    free(layers[1].numbers);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    for (uint32_t seed = 1; seed <= PICTURES; seed += step) {
        check_picture(seed);
    }
    return 0;
}
