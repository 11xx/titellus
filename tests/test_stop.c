#include <stdatomic.h>
#include <string.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"
#include "make_file.h"

/*
 * A reader is asked to stop at each of its questions in turn, and gets too little memory in many ways. It has to say
 * so, and to read the right pixels when it is asked again. The arguments choose others: a first number, two counts, and
 * a step, with which only each step-th question and limit is tried.
 */
enum {
    PAGES = 6,
    MADE = 40,
    MOST_SIDE = 900,
    DEEP_SIDE = 400,
    PHOTOGRAPH_SIDE = 560,
    MEMORY_STEPS = 40,
};

typedef struct stopper {
    _Atomic uint32_t left; /* times that it still says to go on */
    _Atomic bool has_stopped;
} stopper;

static bool ask(void *context) {
    stopper *s = context;
    uint32_t left = atomic_load(&s->left);
    while (left > 0U && !atomic_compare_exchange_weak(&s->left, &left, left - 1U)) {
    }
    if (left == 0U) {
        atomic_store(&s->has_stopped, true);
    }
    return left == 0U;
}

typedef struct sample {
    const uint8_t *file;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t threads;
    titellus_layout layout;
    size_t stride;
    uint8_t *want; /* what it reads as in peace */
    uint8_t *got;
} sample;

static titellus_rectangle whole(const sample *s) {
    return (titellus_rectangle){.width = s->width, .height = s->height};
}

static void check_pixels(const sample *s) {
    CHECK(memcmp(s->want, s->got, s->stride * s->height) == 0);
    memset(s->got, 0, s->stride * s->height);
}

/* Reads with one more question answered each time. The reader that was stopped then reads once more. */
static void check_stops(const sample *s, uint32_t step) {
    for (uint32_t steps = 0;; steps += step) {
        stopper stop = {.left = steps};
        const titellus_options options = {.threads = s->threads, .cancelled = ask, .cancel_context = &stop};
        titellus_reader *reader = NULL;
        titellus_status status = titellus_reader_open(s->file, s->size, &options, &reader);
        CHECK(status == TITELLUS_OK || (status == TITELLUS_CANCELLED && reader == NULL));
        if (status == TITELLUS_OK) {
            CHECK(!atomic_load(&stop.has_stopped));
            status = titellus_reader_read(reader, whole(s), s->layout, s->got, s->stride);
            CHECK(status == (atomic_load(&stop.has_stopped) ? TITELLUS_CANCELLED : TITELLUS_OK));
        }
        const bool is_over = !atomic_load(&stop.has_stopped);
        if (reader != NULL) {
            atomic_store(&stop.left, UINT32_MAX);
            CHECK(titellus_reader_read(reader, whole(s), s->layout, s->got, s->stride) == TITELLUS_OK);
            check_pixels(s);
        }
        titellus_reader_close(reader);
        if (is_over) {
            return;
        }
    }
}

static titellus_status read_within(const sample *s, size_t memory) {
    const titellus_options options = {.threads = s->threads, .memory = memory};
    const titellus_status status = titellus_read(s->file, s->size, &options, s->layout, s->got, s->stride);
    CHECK(status == TITELLUS_OK || status == TITELLUS_TOO_LARGE);
    if (status == TITELLUS_OK) {
        check_pixels(s);
    }
    return status;
}

/* Finds about how much memory is enough, and tries many limits below that. */
static void check_memory(const sample *s, uint32_t step) {
    size_t enough = 1U << 10U;
    while (read_within(s, enough) != TITELLUS_OK) {
        enough *= 2U;
    }
    for (size_t i = 1; i < MEMORY_STEPS; i += step) {
        (void)read_within(s, enough / MEMORY_STEPS * i + i);
    }
}

static void check_file(sample *s, uint32_t step) {
    s->stride = (size_t)s->width * ((s->layout == TITELLUS_RGBA) ? 4U : 8U);
    s->want = calloc(s->height, s->stride);
    s->got = calloc(s->height, s->stride);
    CHECK(s->want != NULL && s->got != NULL);
    const titellus_options options = {.threads = 1U};
    const titellus_status status = titellus_read(s->file, s->size, &options, s->layout, s->want, s->stride);
    CHECK(status == TITELLUS_OK || status == TITELLUS_UNSUPPORTED);
    if (status == TITELLUS_OK) {
        check_stops(s, step);
        check_memory(s, step);
    }
    free(s->want);
    free(s->got);
}

int main(int count, char **arguments) {
    const uint32_t first = (count > 1) ? (uint32_t)strtoul(arguments[1], NULL, 10) : 1U;
    const uint32_t pages = (count > 2) ? (uint32_t)strtoul(arguments[2], NULL, 10) : PAGES;
    const uint32_t made = (count > 3) ? (uint32_t)strtoul(arguments[3], NULL, 10) : MADE;
    const uint32_t step = (count > 4) ? (uint32_t)strtoul(arguments[4], NULL, 10) : 1U;
    CHECK(step > 0U);
    for (uint32_t i = first; i < first + pages; ++i) {
        const titellus_picture page = draw_page(i, MOST_SIDE);
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
        check_file(&(sample){.file = file,
                             .size = size,
                             .width = page.width,
                             .height = page.height,
                             .layout = TITELLUS_RGBA,
                             .threads = 1U + i % 4U},
                   step);
        titellus_free(file);
        free((void *)(uintptr_t)page.pixels);
    }
    for (uint32_t i = first; i < first + pages; ++i) {
        const bool is_photograph = i % 8U == 1U;
        const titellus_picture page = is_photograph ? draw_photograph(i, PHOTOGRAPH_SIDE) : draw_page(i, DEEP_SIDE);
        const titellus_picture deep = deepen_page(&page, TITELLUS_RGB16, 8U + i % 9U, (deep_curve)(i % DEEP_CURVES));
        sample s = {.width = page.width, .height = page.height, .layout = TITELLUS_RGBA16, .threads = 1U + i % 4U};
        uint8_t *file = NULL;
        CHECK(titellus_write(&deep, NULL, &file, &s.size) == TITELLUS_OK);
        s.file = file;
        check_file(&s, step);
        titellus_free(file);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
    for (uint32_t i = first; i < first + made; ++i) {
        made_file f;
        made_file_open(i, 0U, &f);
        check_file(&(sample){.file = f.data,
                             .size = f.size,
                             .width = f.width,
                             .height = f.height,
                             .layout = TITELLUS_RGBA,
                             .threads = 1U + i % 4U},
                   step);
        made_file_close(&f);
    }
    return 0;
}
