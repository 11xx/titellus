#include "damage_case.h"

#include <string.h>

#include "check.h"

enum {
    MOST_PIXELS = 1 << 21, /* of a picture that is read as a whole */
    MOST_SIDE = 200, /* of a rectangle */
};

static uint32_t smaller(uint32_t a, uint32_t b) {
    return (a < b) ? a : b;
}

static titellus_status read_part(const uint8_t *data, size_t size, titellus_rectangle r, titellus_layout layout,
                                 uint8_t **pixels) {
    const titellus_options options = {.threads = 2U, .memory = DAMAGE_MEMORY, .may_round = true};
    const size_t bytes = (layout == TITELLUS_RGBA) ? 4U : 8U;
    titellus_reader *reader;
    titellus_status status = titellus_reader_open(data, size, &options, &reader);
    if (status != TITELLUS_OK) {
        return status;
    }
    *pixels = malloc(r.width * r.height * bytes);
    CHECK(*pixels != NULL);
    status = titellus_reader_read(reader, r, layout, *pixels, r.width * bytes);
    /* A failure leaves the reader as good as new. */
    const titellus_rectangle corner = {.width = 1U, .height = 1U};
    uint8_t pixel[8];
    (void)titellus_reader_read(reader, corner, layout, pixel, sizeof pixel);
    titellus_reader_close(reader);
    return status;
}

static void read_colours(const uint8_t *data, size_t size, const titellus_info *info) {
    uint8_t *profile = NULL;
    size_t profile_size = 0;
    const titellus_status status = titellus_read_profile(data, size, &profile, &profile_size);
    CHECK(status != TITELLUS_BAD_ARGUMENT && status != TITELLUS_NO_MEMORY);
    CHECK((profile != NULL) == (status == TITELLUS_OK && info->has_profile) &&
          (profile != NULL) == (profile_size > 0U));
    titellus_free(profile);
}

titellus_status damage_case(const uint8_t *data, size_t size, uint32_t choice) {
    titellus_info info;
    titellus_status status = titellus_read_info(data, size, &info);
    if (status != TITELLUS_OK) {
        return status;
    }
    CHECK(info.width > 0U && info.height > 0U);
    read_colours(data, size, &info);
    const titellus_layout layout = (choice / 17U % 2U == 0U) ? TITELLUS_RGBA : TITELLUS_RGBA16;
    const size_t bytes = (layout == TITELLUS_RGBA) ? 4U : 8U;
    titellus_rectangle r = {.left = choice % info.width, .top = choice / 7U % info.height};
    r.width = 1U + choice / 11U % smaller(info.width - r.left, MOST_SIDE);
    r.height = 1U + choice / 13U % smaller(info.height - r.top, MOST_SIDE);
    uint8_t *part = NULL;
    const titellus_status part_status = read_part(data, size, r, layout, &part);
    if ((uint64_t)info.width * info.height > MOST_PIXELS) {
        free(part);
        return part_status;
    }
    const size_t stride = info.width * bytes;
    uint8_t *whole = malloc(stride * info.height);
    CHECK(whole != NULL);
    const titellus_options options = {.threads = 1U, .memory = DAMAGE_MEMORY, .may_round = true};
    status = titellus_read(data, size, &options, layout, whole, stride);
    CHECK(status != TITELLUS_BAD_ARGUMENT && status != TITELLUS_NO_MEMORY);
    for (uint32_t y = 0; status == TITELLUS_OK && part_status == TITELLUS_OK && y < r.height; ++y) {
        const uint8_t *want = whole + (size_t)(r.top + y) * stride + r.left * bytes;
        CHECK(memcmp(part + y * r.width * bytes, want, r.width * bytes) == 0);
    }
    CHECK(status != TITELLUS_OK || part_status == TITELLUS_OK);
    free(whole);
    free(part);
    return status;
}
