#include <pthread.h>
#include <string.h>

#include "check.h"
#include "cpu.h"
#include "read_direct.h"
#include "read_sheet.h"

/* Puts patches from one group of a sheet on pixels while another thread writes the group beside it. */
enum {
    DIM = 128,
    WIDTH = 2 * DIM,
    HEIGHT = 24,
    MOST_BYTES = 4,
    BEHIND = 64, /* bytes behind the ink that may be read */
    PLACE = 3, /* where patches lie on the page */
    PAGE = DIM + 8,
};

static uint32_t next(uint32_t *state) {
    *state = *state * 1664525U + 1013904223U;
    return *state >> 16U;
}

static void *write_beside(void *context) {
    const tit_read_frame *sheet = context;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        uint8_t *low = tit_ink_at(sheet, DIM, y);
        memset(low, 0xA5, (size_t)DIM * sheet->ink_bytes);
        memset(low + tit_ink_stride(sheet), 0xA5, (size_t)DIM * sheet->ink_bytes);
    }
    return NULL;
}

/* A patch that ends some columns before the group does. */
static void check_patch(tit_direct *d, uint32_t width, uint32_t before_end, tit_blend_mode mode, uint32_t *state) {
    enum { STRIDE = PAGE * MOST_BYTES };
    const tit_read_frame *sheet = &d->frames[0];
    const uint32_t bytes = sheet->ink_bytes;
    tit_patch_source source = {.left = DIM - before_end - width, .width = width, .height = HEIGHT};
    tit_blend blends[2] = {{.mode = (uint8_t)mode}, {.mode = (uint8_t)mode}};
    const tit_patch patch = {.left = PLACE};
    d->frame->patches.sources = &source;
    d->frame->patches.blends = blends;
    uint8_t page[HEIGHT * STRIDE];
    uint8_t expected[HEIGHT * STRIDE];
    for (size_t i = 0; i < sizeof page; ++i) {
        page[i] = (uint8_t)(next(state) % 100U);
    }
    memcpy(expected, page, sizeof page);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        const uint8_t *low = tit_ink_at(sheet, source.left, y);
        uint8_t *to = expected + (size_t)y * STRIDE + (size_t)PLACE * bytes;
        for (uint32_t i = 0; i < width * bytes; ++i) {
            to[i] = (uint8_t)(low[i] + ((mode == TIT_BLEND_ADD) ? to[i] : 0U));
        }
    }
    CHECK(tit_direct_put_patch(d, &patch, (tit_area){.width = PAGE, .height = HEIGHT}, page));
    CHECK(memcmp(page, expected, sizeof page) == 0);
}

static void check_sheet(uint32_t bytes, bool has_avx2) {
    uint32_t state = bytes;
    uint8_t mixes[2] = {TIT_MIX_DONE, TIT_MIX_NONE};
    tit_read_frame frames[2] = {
        {.header = {.group_dim = DIM, .width = WIDTH, .height = HEIGHT, .columns = 2U, .rows = 1U},
         .ink_bytes = bytes,
         .mixes = mixes},
        {.header = {.group_dim = DIM, .width = PAGE, .height = HEIGHT}},
    };
    const size_t size = 2U * HEIGHT * tit_ink_stride(&frames[0]) + BEHIND;
    frames[0].ink = calloc(size, 1U);
    CHECK(frames[0].ink != NULL);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t i = 0; i < DIM * bytes; ++i) {
            tit_ink_at(&frames[0], 0U, y)[i] = (uint8_t)(next(&state) % 100U);
        }
    }
    const tit_frame_context context = {.kinds = {.colours = 3U, .extras = bytes - 3U}};
    const tit_output output = {
        .step_x = (ptrdiff_t)bytes, .step_y = PAGE * MOST_BYTES, .alpha = (bytes == 4U) ? 3 : TIT_NO_ALPHA};
    tit_direct d = {
        .context = &context, .frames = frames, .frame = &frames[1], .output = &output, .has_avx2 = has_avx2};
    pthread_t other;
    CHECK(pthread_create(&other, NULL, write_beside, &frames[0]) == 0);
    for (uint32_t width = 1; width <= 40U; ++width) {
        for (uint32_t before_end = 0; before_end < 12U; ++before_end) {
            check_patch(&d, width, before_end, TIT_BLEND_ADD, &state);
            check_patch(&d, width, before_end, TIT_BLEND_REPLACE, &state);
        }
    }
    CHECK(pthread_join(other, NULL) == 0);
    free(frames[0].ink);
}

int main(void) {
    for (uint32_t bytes = 3; bytes <= MOST_BYTES; ++bytes) {
        check_sheet(bytes, false);
        check_sheet(bytes, tit_cpu_has_vectors());
    }
    return 0;
}
