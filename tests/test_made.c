#include "titellus.h"

#include "check.h"
#include "make_file.h"

/* Random files of all kinds show what they were made from, as a whole and in parts. */
enum {
    FILES = 400,
    PHOTOS = 100,
    LEARNED = 60,
    LARGE = 24,
    STEEPEST = 8,
    RECTANGLES = 6,
};

static void fail(uint64_t seed, const char *what, titellus_status status) {
    (void)fprintf(stderr, "file %llu: %s: %s\n", (unsigned long long)seed, what, titellus_status_text(status));
    exit(1);
}

/* Whether a row of some layout shows what the made file says. */
static bool is_row_right(const uint8_t *got, const uint8_t *rgba, uint32_t width, titellus_layout layout) {
    const uint32_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
    const bool is_bgr = layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
    const bool shows_alpha = layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
    for (uint32_t x = 0; x < width; ++x, got += bytes, rgba += 4) {
        if (got[is_bgr ? 2 : 0] != rgba[0] || got[1] != rgba[1] || got[is_bgr ? 0 : 2] != rgba[2] ||
            (bytes == 4U && got[3] != (shows_alpha ? rgba[3] : 255U))) {
            return false;
        }
    }
    return true;
}

static void check_rectangles(uint64_t seed, const made_file *f) {
    titellus_reader *reader;
    const titellus_options options = {.threads = (seed % 4U == 0U) ? 0U : (uint32_t)(seed % 4U)};
    titellus_status status = titellus_reader_open(f->data, f->size, &options, &reader);
    if (status != TITELLUS_OK) {
        fail(seed, "open", status);
    }
    uint32_t chance = (uint32_t)seed * 2654435761U + 1U;
    for (uint32_t i = 0; i < RECTANGLES; ++i) {
        uint32_t picks[4];
        for (uint32_t k = 0; k < 4U; ++k) {
            chance = chance * 1664525U + 1013904223U;
            picks[k] = chance >> 12U;
        }
        titellus_rectangle r = {.left = picks[0] % f->width, .top = picks[1] % f->height};
        r.width = 1U + picks[2] % (f->width - r.left);
        r.height = 1U + picks[3] % (f->height - r.top);
        const titellus_layout layout = (titellus_layout)(picks[0] / 7U % 5U);
        const size_t stride = (size_t)r.width * 4U;
        uint8_t *pixels = malloc(stride * r.height);
        CHECK(pixels != NULL);
        status = titellus_reader_read(reader, r, layout, pixels, stride);
        if (status != TITELLUS_OK && (f->is_exact || status != TITELLUS_UNSUPPORTED)) {
            fail(seed, "rectangle", status);
        }
        for (uint32_t y = 0; status == TITELLUS_OK && f->is_exact && y < r.height; ++y) {
            const uint8_t *want = f->rgba + ((size_t)(r.top + y) * f->width + r.left) * 4U;
            if (!is_row_right(pixels + y * stride, want, r.width, layout)) {
                fail(seed, "wrong pixels in a rectangle", TITELLUS_OK);
            }
        }
        free(pixels);
    }
    titellus_reader_close(reader);
}

static void check_whole(uint64_t seed, const made_file *f, uint32_t threads) {
    const size_t stride = (size_t)f->width * 4U;
    uint8_t *pixels = malloc(stride * f->height);
    CHECK(pixels != NULL);
    const titellus_options options = {.threads = threads};
    const titellus_layout layout = (titellus_layout)(seed / 3U % 5U);
    const titellus_status status = titellus_read(f->data, f->size, &options, layout, pixels, stride);
    if (status != TITELLUS_OK && (f->is_exact || status != TITELLUS_UNSUPPORTED)) {
        fail(seed, "whole picture", status);
    }
    for (uint32_t y = 0; status == TITELLUS_OK && f->is_exact && y < f->height; ++y) {
        if (!is_row_right(pixels + y * stride, f->rgba + y * stride, f->width, layout)) {
            fail(seed, "wrong pixels", status);
        }
    }
    free(pixels);
}

static void check_file(uint64_t seed, made_file *f) {
    titellus_info info;
    const titellus_status status = titellus_read_info(f->data, f->size, &info);
    if (status != TITELLUS_OK) {
        fail(seed, "information", status);
    }
    CHECK(info.width == f->width && info.height == f->height && info.has_alpha == f->has_alpha && info.can_read &&
          info.has_other_colours == f->has_profile && info.is_multiplied == f->is_multiplied);
    check_whole(seed, f, 1U + (uint32_t)(seed % 3U));
    check_rectangles(seed, f);
    made_file_close(f);
}

/* Arguments: the first number, and how many files of each kind there are. */
int main(int count, char **values) {
    const uint64_t first = (count > 1) ? strtoull(values[1], NULL, 10) : 0U;
    const uint64_t files = (count > 2) ? strtoull(values[2], NULL, 10) : (uint64_t)FILES;
    const uint64_t photos = (count > 3) ? strtoull(values[3], NULL, 10) : (uint64_t)PHOTOS;
    const uint64_t learned = (count > 4) ? strtoull(values[4], NULL, 10) : (uint64_t)LEARNED;
    const uint64_t large = (count > 5) ? strtoull(values[5], NULL, 10) : (uint64_t)LARGE;
    const uint64_t steepest = (count > 6) ? strtoull(values[6], NULL, 10) : (uint64_t)STEEPEST;
    for (uint64_t seed = first; seed < first + files; ++seed) {
        made_file f;
        made_file_open(seed, 0U, &f);
        check_file(seed, &f);
    }
    for (uint64_t seed = first; seed < first + photos; ++seed) {
        made_file f;
        made_photo_open(seed, &f);
        check_file(seed, &f);
    }
    for (uint64_t seed = first; seed < first + learned; ++seed) {
        made_file f;
        made_learned_open(seed, &f);
        check_file(seed, &f);
    }
    for (uint64_t seed = first; seed < first + large; ++seed) {
        made_file f;
        made_large_open(seed, &f);
        check_file(seed, &f);
    }
    for (uint64_t seed = first; seed < first + steepest; ++seed) {
        made_file f;
        made_steepest_open(seed, &f);
        check_file(seed, &f);
    }
    return 0;
}
