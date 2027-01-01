#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"
#include "titellus.h"

/* The library is used by a function that it calls itself, on the caller's thread and on others. */
enum {
    WIDTH = 400,
    HEIGHT = 300,
    PAGES = 4,
    MOST_SIDE = 900,
    PATIENCE = 40, /* so many questions go by between two calls, or the test takes too long */
    OWN_THREADS = 2, /* of the calls inside */
};

typedef struct inner {
    titellus_picture picture;
    const uint8_t *file;
    size_t size;
    _Atomic uint32_t asked;
    _Atomic bool busy;
    _Atomic uint32_t helped; /* calls from other threads than the first one */
    pthread_t first;
} inner;

static void use_library(const inner *in, uint32_t threads) {
    static _Thread_local uint8_t pixels[HEIGHT][WIDTH][4];
    const titellus_options options = {.threads = threads};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&in->picture, &options, &file, &size) == TITELLUS_OK);
    CHECK(size == in->size && memcmp(file, in->file, size) == 0);
    CHECK(titellus_read(file, size, &options, TITELLUS_RGBA, pixels[0][0], sizeof pixels[0]) == TITELLUS_OK);
    CHECK(memcmp(pixels, in->picture.pixels, sizeof pixels) == 0);
    titellus_free(file);
}

/* Never says to stop. One thread at a time uses the library. */
static bool ask(void *context) {
    inner *in = context;
    const bool is_first = pthread_equal(pthread_self(), in->first) != 0;
    const bool is_turn = atomic_fetch_add(&in->asked, 1U) % PATIENCE == 0U || (!is_first && in->helped == 0U);
    if (is_turn && !atomic_exchange(&in->busy, true)) {
        use_library(in, is_first ? 1U : OWN_THREADS);
        use_library(in, 1U);
        atomic_fetch_add(&in->helped, is_first ? 0U : 1U);
        atomic_store(&in->busy, false);
    }
    return false;
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    static uint8_t noise[HEIGHT][WIDTH][4]; /* each worker of the writer has memory of its own for a photograph */
    uint32_t random = 1U;
    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
        random = random * 1103515245U + 12345U;
        const uint8_t pixel[4] = {(uint8_t)(random >> 16U), (uint8_t)(random >> 20U), (uint8_t)(random >> 12U), 255U};
        memcpy(noise[i / WIDTH][i % WIDTH], pixel, sizeof pixel);
    }
    inner in = {
        .picture = {.pixels = noise[0][0],
                    .stride = sizeof noise[0],
                    .width = WIDTH,
                    .height = HEIGHT,
                    .layout = TITELLUS_RGBA},
        .first = pthread_self(),
    };
    uint8_t *file = NULL;
    CHECK(titellus_write(&in.picture, NULL, &file, &in.size) == TITELLUS_OK);
    in.file = file;
    for (uint32_t i = 0; i < PAGES || atomic_load(&in.helped) == 0U; i += step) {
        const titellus_options options = {.threads = 4U, .cancelled = ask, .cancel_context = &in};
        const titellus_picture page = draw_page(i, MOST_SIDE);
        const size_t stride = (size_t)page.width * 4U;
        uint8_t *outer = NULL;
        size_t size = 0;
        CHECK(titellus_write(&page, &options, &outer, &size) == TITELLUS_OK);
        uint8_t *pixels = malloc(stride * page.height);
        uint8_t *want = malloc(stride * page.height);
        CHECK(pixels != NULL && want != NULL);
        CHECK(titellus_read(outer, size, NULL, TITELLUS_RGBA, want, stride) == TITELLUS_OK);
        CHECK(titellus_read(outer, size, &options, TITELLUS_RGBA, pixels, stride) == TITELLUS_OK);
        CHECK(memcmp(pixels, want, stride * page.height) == 0);
        free(want);
        free(pixels);
        titellus_free(outer);
        free((void *)(uintptr_t)page.pixels);
    }
    free(file);
    return 0;
}
