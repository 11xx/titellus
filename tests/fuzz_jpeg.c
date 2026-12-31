#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "make_jpeg.h"
#include "titellus-jpeg.h"

/*
 * For clang's libFuzzer: JPEG files to be written, and JPEG XL files with recipes to be restored, by how they begin.
 * Now and then it is given a new one, or one whose recipe has a few bits turned over.
 */
enum {
    NEW_FILE_ONE_IN = 16,
    BROKEN_RECIPE_ONE_IN = 4,
    MOST_SIDE = 120,
    MEMORY = 1 << 26,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t most, unsigned int seed);
size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t most);

static uint32_t next(uint32_t *random) {
    *random ^= *random << 13U;
    *random ^= *random >> 17U;
    *random ^= *random << 5U;
    return *random >> 8U;
}

static bool is_jpeg(const uint8_t *data, size_t size) {
    return size >= 2U && data[0] == 0xFFU && data[1] == 0xD8U;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const titellus_jpeg_options options = {.threads = 1U + (uint32_t)size % 2U, .memory = MEMORY};
    uint8_t *out = NULL;
    size_t out_size = 0;
    if (is_jpeg(data, size)) {
        const titellus_jpeg_status status = titellus_jpeg_write(data, size, &options, &out, &out_size);
        CHECK(status != TITELLUS_JPEG_NOT_EXACT && (status == TITELLUS_JPEG_OK) == (out != NULL));
        titellus_jpeg_free(out);
        return 0;
    }
    if (titellus_jpeg_restore(data, size, &options, &out, &out_size) == TITELLUS_JPEG_OK) {
        uint8_t *again = NULL;
        size_t again_size = 0;
        CHECK(titellus_jpeg_write(out, out_size, &options, &again, &again_size) != TITELLUS_JPEG_NOT_EXACT);
        titellus_jpeg_free(again);
    }
    titellus_jpeg_free(out);
    return 0;
}

static jpeg_plan random_plan(uint32_t *random) {
    jpeg_plan p = {.width = 1U + next(random) % MOST_SIDE, .height = 1U + next(random) % MOST_SIDE};
    p.components = (next(random) % 3U == 0U) ? 1U : 3U;
    p.is_rgb = p.components == 3U && next(random) % 4U == 0U;
    if (p.components == 3U && !p.is_rgb) {
        p.across = 1U + next(random) % 2U;
        p.down = 1U + next(random) % 2U;
    } else {
        p.across = 1U;
        p.down = 1U;
    }
    p.scans = (made_scans)(next(random) % MADE_SCAN_KINDS);
    p.interval = (next(random) % 3U == 0U) ? 1U + next(random) % 9U : 0U;
    p.detail = next(random) % 9U;
    p.shares_quants = next(random) % 3U == 0U;
    p.has_wide_quants = next(random) % 4U == 0U;
    p.has_idle_runs = next(random) % 3U == 0U;
    p.has_early_ends = next(random) % 3U == 0U;
    p.has_odd_padding = next(random) % 3U == 0U;
    p.has_notes = next(random) % 3U == 0U;
    p.has_odd_bytes = next(random) % 3U == 0U;
    return p;
}

/* A new JPEG file, or what is written of it. */
static size_t draw(uint8_t *data, size_t most, uint32_t *random) {
    const jpeg_plan plan = random_plan(random);
    size_t size = 0;
    uint8_t *file = make_jpeg(&plan, next(random), &size);
    if (next(random) % 3U != 0U) {
        const titellus_jpeg_options options = {.threads = 1U, .skip_check = true};
        uint8_t *written = NULL;
        CHECK(titellus_jpeg_write(file, size, &options, &written, &size) == TITELLUS_JPEG_OK);
        free(file);
        file = written;
    }
    const size_t taken = (size < most) ? size : most;
    memcpy(data, file, taken);
    free(file);
    return taken;
}

/* Turns some bits over in the box "jbrd", which holds nothing that a check would find. */
static bool break_recipe(uint8_t *data, size_t size, uint32_t *random) {
    enum { FIRST_BOX = 32, TYPE = 4, HEADER = 8 };
    if (size < FIRST_BOX + HEADER + 1U || memcmp(data + FIRST_BOX + TYPE, "jbrd", 4) != 0) {
        return false;
    }
    const size_t whole = (size_t)data[FIRST_BOX + 2] << 8U | data[FIRST_BOX + 3];
    const size_t length = (whole > HEADER && whole <= size - FIRST_BOX) ? whole - HEADER : 1U;
    for (uint32_t i = 1U + next(random) % 3U; i > 0U; --i) {
        data[FIRST_BOX + HEADER + next(random) % length] ^= (uint8_t)(1U << next(random) % 8U);
    }
    return true;
}

size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t most, unsigned int seed) {
    uint32_t random = seed * 2654435761U | 1U;
    if (seed % NEW_FILE_ONE_IN == 0U) {
        return draw(data, most, &random);
    }
    if (seed % BROKEN_RECIPE_ONE_IN == 1U && break_recipe(data, size, &random)) {
        return size;
    }
    return LLVMFuzzerMutate(data, size, most);
}
