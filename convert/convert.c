#include "titellus-convert.h"

#include <stdlib.h>
#include <string.h>

enum {
    BAND_PIXELS = 16 * 1024 * 1024, /* of a long page that are in memory at once */
    BAND_STEP = 1024, /* rows of the largest group, so that no group is read for two bands */
};

const char *const titellus_convert_types[] = {"image/jxl", "image/png", NULL};

/* A band of the picture that several pieces of the PNG are taken from. */
typedef struct pages {
    titellus_reader *reader;
    titellus_layout layout;
    titellus_rectangle band; /* that the pixels are of; without rows at first */
    uint32_t height; /* of the picture */
    uint32_t most_rows;
    size_t stride;
    uint8_t *pixels;
    titellus_status status;
} pages;

static bool read_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    pages *p = context;
    while (rows > 0U) {
        titellus_rectangle *band = &p->band;
        if (first_row >= band->top + band->height) {
            band->top += band->height;
            band->height = (p->height - band->top < p->most_rows) ? p->height - band->top : p->most_rows;
            p->status = titellus_reader_read(p->reader, *band, p->layout, p->pixels, p->stride);
            if (p->status != TITELLUS_OK) {
                return false;
            }
        }
        memcpy(pixels, p->pixels + (size_t)(first_row - band->top) * p->stride, p->stride);
        pixels += stride;
        first_row += 1U;
        rows -= 1U;
    }
    return true;
}

static titellus_status convert_to_png(const uint8_t *file, size_t size, const titellus_options *options,
                                      const titellus_sink *sink) {
    titellus_info info;
    titellus_status status = titellus_read_info(file, size, &info);
    if (status != TITELLUS_OK) {
        return status;
    }
    if (!info.can_read || info.has_other_colours || info.is_multiplied || info.bits > 8U) {
        return TITELLUS_UNSUPPORTED;
    }
    const uint32_t steps = BAND_PIXELS / BAND_STEP / info.width;
    const uint32_t most_rows = ((steps == 0U) ? 1U : steps) * BAND_STEP;
    pages p = {
        .layout = info.has_alpha ? TITELLUS_RGBA : TITELLUS_RGB,
        .band = {.width = info.width},
        .height = info.height,
        .most_rows = (most_rows < info.height) ? most_rows : info.height,
        .stride = (size_t)info.width * (info.has_alpha ? 4U : 3U),
    };
    if (p.stride > SIZE_MAX / p.most_rows) {
        return TITELLUS_TOO_LARGE;
    }
    status = titellus_reader_open(file, size, options, &p.reader);
    if (status != TITELLUS_OK) {
        return status;
    }
    p.pixels = malloc(p.stride * p.most_rows);
    if (p.pixels == NULL) {
        status = TITELLUS_NO_MEMORY;
    } else {
        const titellus_rows rows = {
            .read = read_rows,
            .context = &p,
            .width = info.width,
            .height = info.height,
            .layout = p.layout,
        };
        status = titellus_write_png(&rows, options, sink);
        status = (status == TITELLUS_SOURCE_FAILED) ? p.status : status;
    }
    free(p.pixels);
    titellus_reader_close(p.reader);
    return status;
}

titellus_status titellus_convert(const uint8_t *file, size_t size, const char *type, const titellus_options *options,
                                 const titellus_sink *sink) {
    if (strcmp(type, titellus_convert_types[1]) == 0) {
        return convert_to_png(file, size, options, sink);
    }
    if (strcmp(type, titellus_convert_types[0]) != 0) {
        return TITELLUS_BAD_ARGUMENT;
    }
    return sink->write(sink->context, file, size) ? TITELLUS_OK : TITELLUS_SINK_FAILED;
}
