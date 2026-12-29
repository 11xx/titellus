#include <string.h>

#include "check.h"
#include "deep_page.h"
#include "draw_page.h"

/* Pictures of more than 8 bits, and grey ones, are written, read back and compared. */
enum {
    PAGES = 260,
    MOST_SIDE = 330,
    LARGE_PAGES = 5,
    LARGE_SIDE = 1500,
    PHOTOGRAPHS = 3,
};

static const titellus_layout layouts[] = {
    TITELLUS_GREY,   TITELLUS_GREY_ALPHA, TITELLUS_RGB16,        TITELLUS_RGBA16,
    TITELLUS_BGRA16, TITELLUS_GREY16,     TITELLUS_GREY_ALPHA16,
};

enum {
    LAYOUTS = sizeof layouts / sizeof *layouts,
};

/* Compares all pixels that a file gives in a layout. */
static void check_layout(const titellus_picture *picture, const uint8_t *file, size_t size, titellus_layout layout,
                         uint32_t bits, uint32_t threads) {
    const uint32_t most = (1U << bits) - 1U;
    const size_t stride = (size_t)picture->width * deep_samples(layout) * (deep_is_wide(layout) ? 2U : 1U);
    uint8_t *pixels = malloc(stride * picture->height);
    CHECK(pixels != NULL);
    const titellus_options options = {.threads = threads};
    CHECK(titellus_read(file, size, &options, layout, pixels, stride) == TITELLUS_OK);
    for (uint32_t y = 0; y < picture->height; ++y) {
        for (uint32_t x = 0; x < picture->width; ++x) {
            uint32_t want[4];
            uint32_t got[4];
            deep_pixel(picture->pixels, picture->stride, picture->layout, most, x, y, want);
            deep_pixel(pixels, stride, layout, most, x, y, got);
            want[3] = deep_has_alpha(layout) ? want[3] : most;
            CHECK(memcmp(want, got, sizeof want) == 0);
        }
    }
    free(pixels);
}

/* Writes a picture with one thread and with several, which has to give the same file, and reads it. */
static size_t check_picture(const titellus_picture *picture, uint32_t bits, uint32_t threads) {
    uint8_t *files[2];
    size_t sizes[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        const titellus_options options = {.threads = (i == 0U) ? 1U : threads};
        CHECK(titellus_write(picture, &options, &files[i], &sizes[i]) == TITELLUS_OK);
    }
    CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
    titellus_info info;
    CHECK(titellus_read_info(files[0], sizes[0], &info) == TITELLUS_OK);
    CHECK(info.can_read && !info.has_other_colours && info.primaries == 1U && info.transfer == 13U);
    CHECK(info.width == picture->width && info.height == picture->height && info.bits == bits);
    CHECK(info.is_grey == deep_is_grey(picture->layout) && !info.is_multiplied && !info.has_profile);
    check_layout(picture, files[0], sizes[0], info.is_grey ? TITELLUS_GREY_ALPHA16 : TITELLUS_RGBA16, bits, threads);
    check_layout(picture, files[0], sizes[0], (threads % 2U == 0U) ? TITELLUS_BGRA16 : TITELLUS_RGB16, bits, 1U);
    if (bits == 8U) {
        check_layout(picture, files[0], sizes[0], TITELLUS_BGRA, bits, threads);
        check_layout(picture, files[0], sizes[0], info.is_grey ? TITELLUS_GREY : TITELLUS_RGB, bits, 1U);
    }
    titellus_free(files[0]);
    titellus_free(files[1]);
    return sizes[0];
}

static void check_pages(uint32_t first, uint32_t count, uint32_t most_side) {
    for (uint32_t seed = first; seed < first + count; ++seed) {
        const titellus_picture page = draw_page(seed, most_side);
        const titellus_layout layout = layouts[seed % LAYOUTS];
        const uint32_t bits = deep_is_wide(layout) ? 8U + seed / LAYOUTS % 9U : 8U;
        const titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)(seed / 3U % DEEP_CURVES));
        check_picture(&deep, bits, 2U + seed % 7U);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
}

static void check_photographs(void) {
    static const uint32_t depths[PHOTOGRAPHS] = {10U, 16U, 8U};
    static const titellus_layout kinds[PHOTOGRAPHS] = {TITELLUS_RGB16, TITELLUS_BGRA16, TITELLUS_GREY};
    for (uint32_t i = 0; i < PHOTOGRAPHS; ++i) {
        const titellus_picture page = draw_photograph(i + 1U, LARGE_SIDE);
        const titellus_picture deep = deepen_page(&page, kinds[i], depths[i], (i < 2U) ? DEEP_NOISY : DEEP_EVEN);
        check_picture(&deep, depths[i], 3U + i);
        free((void *)(uintptr_t)deep.pixels);
        free((void *)(uintptr_t)page.pixels);
    }
}

int main(void) {
    check_pages(0U, PAGES, MOST_SIDE);
    check_pages(PAGES, LARGE_PAGES, LARGE_SIDE);
    check_photographs();
    return 0;
}
