#include <stdatomic.h>
#include <string.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"
#include "titellus.h"

/* Pictures of all kinds and sizes are written with the same store, and have to come out as they do without one. */
enum {
    PAGES = 48,
    LARGE_SIDE = 1500,
    SMALL_SIDE = 200,
    PHOTOGRAPH_SIDE = 700,
    MOST_THREADS = 8,
    LITTLE_MEMORY = 1 << 20, /* so little that some pages are written in parts, which take no memory from a store */
};

static bool ask(void *context) {
    _Atomic uint32_t *left = context;
    return atomic_load(left) == 0U || atomic_fetch_sub(left, 1U) == 1U;
}

static bool give_rows(void *context, uint32_t first, uint32_t count, uint8_t *pixels, size_t stride) {
    const titellus_picture *p = context;
    for (uint32_t y = 0; y < count; ++y) {
        memcpy(pixels + y * stride, p->pixels + (first + y) * p->stride, (size_t)p->width * 4U);
    }
    return true;
}

typedef struct output {
    uint8_t *data;
    size_t size;
    size_t room;
} output;

static bool take_bytes(void *context, const uint8_t *data, size_t size) {
    output *o = context;
    CHECK(size <= o->room - o->size);
    memcpy(o->data + o->size, data, size);
    o->size += size;
    return true;
}

static void check_picture(const titellus_picture *p, titellus_options options, uint32_t questions) {
    titellus_store *store = options.store;
    uint8_t *want = NULL;
    size_t want_size = 0;
    options.store = NULL;
    CHECK(titellus_write(p, &options, &want, &want_size) == TITELLUS_OK);
    options.store = store;
    uint8_t *file = NULL;
    size_t size = 0;
    _Atomic uint32_t left = questions; /* a write that is stopped leaves the store as good as new */
    options.cancelled = ask;
    options.cancel_context = &left;
    const titellus_status status = titellus_write(p, &options, &file, &size);
    CHECK(status == TITELLUS_OK || status == TITELLUS_CANCELLED);
    titellus_free(file);
    options.cancelled = NULL;
    CHECK(titellus_write(p, &options, &file, &size) == TITELLUS_OK);
    CHECK(size == want_size && memcmp(file, want, size) == 0);
    titellus_free(file);
    if (p->layout == TITELLUS_RGBA) {
        const titellus_rows rows = {.read = give_rows,
                                    .context = (void *)(uintptr_t)p,
                                    .width = p->width,
                                    .height = p->height,
                                    .layout = p->layout};
        output o = {.data = malloc(want_size), .room = want_size};
        CHECK(o.data != NULL);
        const titellus_sink sink = {.write = take_bytes, .context = &o};
        CHECK(titellus_write_rows(&rows, &options, &sink) == TITELLUS_OK);
        CHECK(o.size == want_size && memcmp(o.data, want, o.size) == 0);
        free(o.data);
    }
    titellus_free(want);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    titellus_store *store = NULL;
    CHECK(titellus_store_open(&store) == TITELLUS_OK);
    for (uint32_t i = 0; i < PAGES; i += step) {
        const titellus_picture page = (i % 6U == 5U)
                                          ? draw_photograph(i, PHOTOGRAPH_SIDE)
                                          : draw_page(i, (i % 3U == 0U) ? (uint32_t)LARGE_SIDE : (uint32_t)SMALL_SIDE);
        const titellus_options options = {
            .threads = 1U + i % MOST_THREADS, .memory = (i % 4U == 3U) ? (size_t)LITTLE_MEMORY : 0U, .store = store};
        check_picture(&page, options, i * i % 97U);
        if (i % 5U == 0U) {
            const titellus_picture deep =
                deepen_page(&page, TITELLUS_RGB16, 8U + i % 9U, (deep_curve)(i % DEEP_CURVES));
            check_picture(&deep, options, i);
            free((void *)(uintptr_t)deep.pixels);
        }
        free((void *)(uintptr_t)page.pixels);
    }
    titellus_store_close(store);
    titellus_store_close(NULL);
    return 0;
}
