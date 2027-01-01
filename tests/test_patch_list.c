#include <stdlib.h>

#include "check.h"
#include "patches.h"
#include "steps.h"
#include "titellus.h"

/* Each row of dots repeats the same steps, including a long step left at the turn of the row. */
enum { ACROSS = 100, ROWS = 100, DOTS = ACROSS * ROWS, WIDTH = ACROSS * 5, HEIGHT = ROWS * 3 };

static void add_colour(tit_file *frames, tit_pool *pool, const int32_t *colour, const tit_bits *patches, bool alpha) {
    const bool sheet = patches == NULL;
    tit_step steps[HEIGHT] = {{0}};
    uint32_t ends[HEIGHT];
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        ends[y] = y + 1U;
    }
    const tit_step_rows rows = {.steps = steps, .ends = ends};
    const tit_stepped layer = {
        .frame = {.kind = sheet ? TIT_FRAME_SHEET : TIT_FRAME_PICTURE,
                  .width = sheet ? 1U : WIDTH,
                  .height = sheet ? 1U : HEIGHT,
                  .group_dim = TIT_STEPS_GROUP,
                  .has_alpha = alpha},
        .bands = &rows,
        .band_rows = HEIGHT,
        .palette = colour,
        .colours = 1U,
        .channels = alpha ? 4U : 3U,
    };
    tit_indexed_code code = {0};
    CHECK(tit_code_steps(&code, pool, &layer) && code.fits && tit_add_indexed(frames, &code, patches));
}

static void check_list(tit_patch_alpha mode) {
    tit_pool *pool = tit_pool_open(2U, 2U, NULL);
    CHECK(pool != NULL);
    const bool alpha = mode != TIT_PATCH_NO_ALPHA;
    const int32_t ink[4] = {41, 67, 92, 54};
    const int32_t ground[4] = {2, 3, 4, 0};
    const tit_patch patch = {.width = 1U, .height = 1U, .count = DOTS};
    tit_spot *spots = malloc(DOTS * sizeof *spots);
    CHECK(spots != NULL);
    for (uint32_t i = 0; i < DOTS; ++i) {
        const uint32_t x = i % ACROSS;
        spots[i] = (tit_spot){.x = 5U * x + x % 3U, .y = 3U * (i / ACROSS)};
    }
    tit_bits patches = {0};
    CHECK(tit_put_patches(&patches, pool, &patch, 1U, spots, mode));
    CHECK(patches.len > 0U && (patches.data[0] & 1U) != 0U); /* the stream has copies */
    tit_file frames = {0};
    add_colour(&frames, pool, ink, NULL, alpha);
    add_colour(&frames, pool, ground, &patches, alpha);
    const tit_format format = tit_usual_format(alpha);
    tit_file file = {0};
    tit_bits header = {0};
    CHECK(tit_put_file_header(&header, pool, WIDTH, HEIGHT, &format, &frames) && tit_add_bits(&file, &header));
    CHECK(tit_add_parts(&file, frames.parts, frames.count));
    size_t size = 0;
    uint8_t *data = tit_join_file(pool, &file, &size);
    uint8_t *read = NULL;
    CHECK(data != NULL && titellus_read_new(data, size, NULL, TITELLUS_RGBA, &read, NULL) == TITELLUS_OK);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const bool dot = y % 3U == 0U && x % 5U == x / 5U % 3U;
            const uint8_t *pixel = read + (y * WIDTH + x) * 4U;
            for (uint32_t c = 0; c < 3U; ++c) {
                CHECK(pixel[c] == ground[c] + (dot ? ink[c] : 0));
            }
            CHECK(pixel[3] == (!alpha ? 255 : (dot && mode == TIT_PATCH_ADD_ALPHA) ? ink[3] : 0));
        }
    }
    titellus_free(read);
    titellus_free(data);
    tit_pool_close(pool);
    free(spots);
}

/* A run of one unchanging step is cheaper with a lone token. A large coordinate leaves no room for lengths. */
static void check_plain(uint32_t start) {
    tit_pool *pool = tit_pool_open(1U, 1U, NULL);
    tit_spot *spots = malloc(DOTS * sizeof *spots);
    CHECK(pool != NULL && spots != NULL);
    for (uint32_t i = 0; i < DOTS; ++i) {
        spots[i] = (tit_spot){.x = start + i};
    }
    const tit_patch patch = {.width = 1U, .height = 1U, .count = DOTS};
    tit_bits bits = {0};
    CHECK(tit_put_patches(&bits, pool, &patch, 1U, spots, TIT_PATCH_NO_ALPHA));
    CHECK(bits.len > 0U && (bits.data[0] & 1U) == 0U);
    tit_pool_close(pool);
    free(spots);
}

int main(void) {
    check_plain(0U);
    check_plain(1U << 24U);
    check_list(TIT_PATCH_NO_ALPHA);
    check_list(TIT_PATCH_KEEP_ALPHA);
    check_list(TIT_PATCH_ADD_ALPHA);
    return 0;
}
