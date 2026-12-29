#include <string.h>

#include "check.h"
#include "read_profile.h"
#include "titellus.h"

/* What a file says about its colours comes back, and what it cannot say is refused. */
enum {
    WIDTH = 40,
    HEIGHT = 30,
    MOST_PROFILE = 3000,
    HEADER = 128,
};

static uint16_t samples[HEIGHT][WIDTH][4];

static titellus_picture picture_of(titellus_layout layout, uint32_t bits, const titellus_colour *colour) {
    static const uint8_t count[] = {[TITELLUS_RGB16] = 6, [TITELLUS_RGBA16] = 8, [TITELLUS_GREY16] = 2};
    return (titellus_picture){
        .pixels = (const uint8_t *)samples,
        .stride = (size_t)WIDTH * count[layout],
        .width = WIDTH,
        .height = HEIGHT,
        .layout = layout,
        .bits = bits,
        .colour = colour,
    };
}

static void fill_samples(uint32_t most) {
    for (uint32_t i = 0; i < WIDTH * HEIGHT * 4U; ++i) {
        samples[i / 4U / WIDTH][i / 4U % WIDTH][i % 4U] = (uint16_t)(i * 2654435761U % (most + 1U));
    }
}

/* Writes the picture and compares what comes back. */
static titellus_info check_file(const titellus_picture *picture, const titellus_colour *colour) {
    static uint16_t back[HEIGHT][WIDTH][4];
    uint8_t *file = NULL;
    size_t size = 0;
    titellus_info info;
    CHECK(titellus_write(picture, NULL, &file, &size) == TITELLUS_OK);
    CHECK(titellus_read_info(file, size, &info) == TITELLUS_OK && info.can_read);
    CHECK(titellus_read(file, size, NULL, picture->layout, (uint8_t *)back, picture->stride) == TITELLUS_OK);
    CHECK(memcmp(back, samples, picture->stride * HEIGHT) == 0);
    uint8_t *profile = (uint8_t *)back;
    size_t profile_size = 1;
    CHECK(titellus_read_profile(file, size, &profile, &profile_size) == TITELLUS_OK);
    if (colour != NULL && colour->profile != NULL) {
        CHECK(info.has_profile && info.has_other_colours && profile_size == colour->profile_size);
        CHECK(memcmp(profile, colour->profile, profile_size) == 0);
        /* Wherever the file ends, that is all that is wrong. */
        for (size_t cut = 0; cut < size; cut += 1U + size / 200U) {
            uint8_t *none = NULL;
            const titellus_status status = titellus_read_profile(file, cut, &none, &profile_size);
            CHECK(status == TITELLUS_CUT_OFF || (status == TITELLUS_OK && none != NULL));
            titellus_free(none);
        }
    } else {
        CHECK(!info.has_profile && profile == NULL && profile_size == 0U);
    }
    titellus_free(profile);
    titellus_free(file);
    return info;
}

static void check_numbers(void) {
    static const uint8_t primaries[] = {1, 4, 5, 6, 7, 8, 9, 11, 12, 22};
    static const uint8_t transfers[] = {1, 4, 5, 6, 8, 13, 14, 15, 16, 17, 18};
    fill_samples(1023U);
    for (uint32_t i = 0; i < sizeof primaries * sizeof transfers; ++i) {
        const titellus_colour colour = {.primaries = primaries[i / sizeof transfers],
                                        .transfer = transfers[i % sizeof transfers]};
        const titellus_picture picture = picture_of(TITELLUS_RGBA16, 10U, &colour);
        const titellus_info info = check_file(&picture, &colour);
        const bool is_twin = colour.transfer == 6U || colour.transfer == 14U || colour.transfer == 15U;
        CHECK(info.primaries == ((colour.primaries == 7U) ? 6U : colour.primaries));
        CHECK(info.transfer == (is_twin ? 1U : colour.transfer) && info.bits == 10U);
        CHECK(info.has_other_colours == (colour.primaries != 1U || colour.transfer != 13U));
    }
    const titellus_colour linear = {.primaries = 1U, .transfer = 8U};
    const titellus_picture grey = picture_of(TITELLUS_GREY16, 12U, &linear);
    const titellus_info info = check_file(&grey, &linear);
    CHECK(info.is_grey && info.primaries == 1U && info.transfer == 8U && info.has_other_colours && info.bits == 12U);
}

/* A header that readers know a profile by, and bytes of all kinds. */
static void make_profile(uint8_t *to, uint32_t size, const char *space) {
    static const char *const platforms[] = {"APPL", "MSFT", "SGI ", "SUNW", "none"};
    for (uint32_t i = 0; i < size; ++i) {
        to[i] = (uint8_t)((i % 7U < 3U) ? 0U : (i * i * 2654435761U) >> 23U);
    }
    memset(to, 0, HEADER);
    for (uint32_t i = 0; i < 4U; ++i) {
        to[i] = (uint8_t)(size >> (24U - 8U * i));
    }
    memcpy(to + 4, "lcms", 4U);
    memcpy(to + 12, "mntr", 4U);
    memcpy(to + 16, space, 4U);
    memcpy(to + 20, "XYZ ", 4U);
    memcpy(to + 36, "acsp", 4U);
    memcpy(to + 40, platforms[size % 5U], 4U);
    /* As many curves as there is room for, of all lengths up to one that is longer than the rest. */
    for (uint32_t at = HEADER + 4U, i = 0; at + 12U < size; at += 12U + i * i * 6U, ++i) {
        memcpy(to + at, "curv\0\0\0", 8U);
        memset(to + at + 8U, 0, 4U);
        to[at + 10U] = (uint8_t)((i * i * 3U) >> 8U);
        to[at + 11U] = (uint8_t)(i * i * 3U);
    }
}

static void check_profiles(void) {
    static uint8_t profile[MOST_PROFILE];
    fill_samples(UINT16_MAX);
    for (uint32_t size = HEADER + 4U; size < MOST_PROFILE; size += 1U + size / 3U) {
        const bool is_grey = size % 2U == 0U;
        make_profile(profile, size, is_grey ? "GRAY" : "RGB ");
        const titellus_colour colour = {.profile = profile, .profile_size = size};
        titellus_picture picture = picture_of(is_grey ? TITELLUS_GREY16 : TITELLUS_RGB16, 0U, &colour);
        const titellus_info info = check_file(&picture, &colour);
        CHECK(info.primaries == 2U && info.transfer == 2U && info.is_grey == is_grey);
        uint8_t *file = NULL;
        size_t file_size = 0;
        picture.layout = is_grey ? TITELLUS_RGB16 : TITELLUS_GREY16; /* the other kind of picture */
        picture.stride = (size_t)WIDTH * 6U;
        CHECK(titellus_write(&picture, NULL, &file, &file_size) == TITELLUS_BAD_ARGUMENT);
        profile[3] ^= 1U;
        picture.layout = is_grey ? TITELLUS_GREY16 : TITELLUS_RGB16;
        CHECK(titellus_write(&picture, NULL, &file, &file_size) == TITELLUS_BAD_ARGUMENT);
    }
}

/* Puts a profile together from its coded form, with all kinds of commands. */
static titellus_status decode(const uint8_t *commands, uint32_t command_size, const uint8_t *data, uint32_t data_size,
                              uint32_t size, uint8_t **profile, size_t *profile_size) {
    uint8_t coded[1000];
    uint32_t count = 0;
    coded[count++] = (uint8_t)(size | 128U);
    coded[count++] = (uint8_t)(size >> 7U);
    coded[count++] = (uint8_t)command_size;
    CHECK(size < 1U << 14U && command_size < 128U && count + command_size + HEADER + data_size <= sizeof coded);
    memcpy(coded + count, commands, command_size);
    count += command_size;
    memset(coded + count, 0, HEADER);
    count += HEADER;
    memcpy(coded + count, data, data_size);
    count += data_size;
    tit_guard guard;
    tit_guard_init(&guard, 1U << 20U, NULL);
    tit_guard_start(&guard, 1U << 20U);
    const tit_coded_profile all = {.bytes = coded, .size = count};
    return tit_profile_decode(&guard, &all, profile, profile_size);
}

static void check_commands(void) {
    /* A list of five parts: one with its name in the data, three curves that begin at 200, and wtpt with 9 bytes. */
    /* Then bytes as they are, in twos and in fours, a point, the start of each type, and pairs of bytes on a line. */
    static const uint8_t commands[] = {
        6, 1, 2 | 64, 200, 1, 5 | 128, 9, 0, 1, 5, 2, 5, 3, 7, 10, 16, 17, 18, 19, 21, 22, 23, 20, 4, 1 | 1 << 2, 6,
    };
    static const uint8_t data[] = {
        'a', 'b', 'c', 'd', 1, 2, 3, 4, 5, /* */
        1,   3,   5,   2,   4, /* */
        1,   5,   2,   6,   3, 7, 4, /* */
        9,   9,   9,   9,   9, 9, 9, 9, 9, 9, 9, 9, /* */
        0,   1,   0,   0,   0, 0,
    };
    static const uint8_t want[] = {
        0,   0,   0,   5,   'a', 'b', 'c', 'd', 0, 0, 0, 188, 0, 0, 0, 0, /* */
        'r', 'T', 'R', 'C', 0,   0,   0,   200, 0, 0, 0, 0, /* */
        'g', 'T', 'R', 'C', 0,   0,   0,   200, 0, 0, 0, 0, /* */
        'b', 'T', 'R', 'C', 0,   0,   0,   200, 0, 0, 0, 0, /* */
        'w', 't', 'p', 't', 0,   0,   0,   200, 0, 0, 0, 9, /* */
        1,   2,   3,   4,   5, /* */
        1,   2,   3,   4,   5, /* */
        1,   2,   3,   4,   5,   6,   7, /* */
        'X', 'Y', 'Z', ' ', 0,   0,   0,   0,   9, 9, 9, 9,   9, 9, 9, 9, 9, 9, 9, 9, /* */
        'X', 'Y', 'Z', ' ', 0,   0,   0,   0, /* */
        'd', 'e', 's', 'c', 0,   0,   0,   0, /* */
        't', 'e', 'x', 't', 0,   0,   0,   0, /* */
        'm', 'l', 'u', 'c', 0,   0,   0,   0, /* */
        'c', 'u', 'r', 'v', 0,   0,   0,   0, /* */
        's', 'f', '3', '2', 0,   0,   0,   0, /* */
        'g', 'b', 'd', ' ', 0,   0,   0,   0, /* */
        'p', 'a', 'r', 'a', 0,   0,   0,   0, /* */
        0,   0,   1,   0,   2,   0, /* */
    };
    uint8_t *profile = NULL;
    size_t size = 0;
    const uint32_t whole = HEADER + sizeof want;
    CHECK(decode(commands, sizeof commands, data, sizeof data, whole, &profile, &size) == TITELLUS_OK);
    CHECK(size == whole && memcmp(profile + HEADER, want, sizeof want) == 0 && memcmp(profile + 36, "acsp", 4U) == 0);
    titellus_free(profile);
    /* Whatever is missing or too much is a fault, */
    for (uint32_t i = 0; i < sizeof commands; ++i) {
        CHECK(decode(commands, i, data, sizeof data, whole, &profile, &size) == TITELLUS_DAMAGED);
    }
    for (uint32_t i = 0; i < sizeof data; ++i) {
        CHECK(decode(commands, sizeof commands, data, i, whole, &profile, &size) == TITELLUS_DAMAGED);
    }
    CHECK(decode(commands, sizeof commands, data, sizeof data, whole + 1U, &profile, &size) == TITELLUS_DAMAGED);
    CHECK(decode(commands, sizeof commands, data, sizeof data, whole - 1U, &profile, &size) == TITELLUS_DAMAGED);
    /* and any other byte gives a profile or a fault, but nothing worse. */
    for (uint32_t i = 0; i < sizeof commands * 256U; ++i) {
        uint8_t changed[sizeof commands];
        memcpy(changed, commands, sizeof commands);
        changed[i / 256U] = (uint8_t)i;
        profile = NULL;
        const titellus_status status = decode(changed, sizeof changed, data, sizeof data, whole, &profile, &size);
        CHECK(status == TITELLUS_DAMAGED || (status == TITELLUS_OK && profile != NULL));
        titellus_free(profile);
    }
}

static void check_refusals(void) {
    uint8_t *file = NULL;
    size_t size = 0;
    fill_samples(1024U);
    titellus_picture picture = picture_of(TITELLUS_RGBA16, 10U, NULL);
    CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_BAD_ARGUMENT); /* 1024 takes 11 bits */
    for (uint32_t bits = 1; bits < 20U; ++bits) {
        fill_samples(100U);
        picture.bits = bits;
        const bool may = bits >= 8U && bits <= 16U;
        CHECK(titellus_write(&picture, NULL, &file, &size) == (may ? TITELLUS_OK : TITELLUS_BAD_ARGUMENT));
        titellus_free(may ? file : NULL);
    }
    static const uint8_t wrong[][2] = {{0, 0}, {1, 0}, {0, 13}, {2, 13}, {1, 2}, {3, 13}, {10, 8}, {1, 7}, {9, 19}};
    picture.bits = 0U;
    for (uint32_t i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        const titellus_colour colour = {.primaries = wrong[i][0], .transfer = wrong[i][1]};
        picture.colour = &colour;
        CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_BAD_ARGUMENT);
    }
}

/* Deeper samples go into 8 bits only when asked to, and colours never into grey. */
static void check_rounding(void) {
    static uint8_t bytes[HEIGHT][WIDTH][4];
    const titellus_options rounding = {.may_round = true};
    uint8_t *file = NULL;
    size_t size = 0;
    titellus_info info;
    fill_samples(4095U);
    titellus_picture picture = picture_of(TITELLUS_RGBA16, 12U, NULL);
    picture.is_multiplied = true;
    CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
    CHECK(titellus_read_info(file, size, &info) == TITELLUS_OK && info.is_multiplied && info.has_alpha);
    CHECK(titellus_read(file, size, NULL, TITELLUS_BGRA, bytes[0][0], sizeof bytes[0]) == TITELLUS_UNSUPPORTED);
    CHECK(titellus_read(file, size, &rounding, TITELLUS_GREY16, bytes[0][0], sizeof bytes[0]) == TITELLUS_UNSUPPORTED);
    CHECK(titellus_read(file, size, &rounding, TITELLUS_BGRA, bytes[0][0], sizeof bytes[0]) == TITELLUS_OK);
    for (uint32_t i = 0; i < WIDTH * HEIGHT * 4U; ++i) {
        const uint32_t channel = (i % 4U < 3U) ? 2U - i % 4U : 3U;
        const uint32_t sample = samples[i / 4U / WIDTH][i / 4U % WIDTH][channel];
        CHECK(bytes[i / 4U / WIDTH][i / 4U % WIDTH][i % 4U] == (sample * 255U + 2047U) / 4095U);
    }
    titellus_free(file);
}

int main(void) {
    check_numbers();
    check_profiles();
    check_commands();
    check_refusals();
    check_rounding();
    return 0;
}
