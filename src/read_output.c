#include "read_output.h"

/* How the coded picture is turned to be shown: first mirrored along its diagonal, then in the shown directions. */
typedef struct turn {
    bool swap;
    bool flip_x;
    bool flip_y;
} turn;

static turn turn_of(uint32_t orientation) {
    static const turn turns[8] = {
        {false, false, false}, {false, true, false}, {false, true, true}, {false, false, true},
        {true, false, false},  {true, true, false},  {true, true, true},  {true, false, true},
    };
    return turns[orientation - 1U];
}

uint32_t tit_layout_bytes(titellus_layout layout) {
    return (layout == TITELLUS_RGB) ? 3U : 4U;
}

void tit_output_size(const tit_picture_header *picture, uint32_t *width, uint32_t *height) {
    const bool swap = turn_of(picture->orientation).swap;
    *width = swap ? picture->height : picture->width;
    *height = swap ? picture->width : picture->height;
}

tit_output tit_output_open(const tit_picture_header *picture, titellus_rectangle rectangle, titellus_layout layout,
                           uint8_t *pixels, size_t stride) {
    const turn t = turn_of(picture->orientation);
    uint32_t width;
    uint32_t height;
    tit_output_size(picture, &width, &height);
    const uint32_t left = t.flip_x ? width - rectangle.left - rectangle.width : rectangle.left;
    const uint32_t top = t.flip_y ? height - rectangle.top - rectangle.height : rectangle.top;
    const ptrdiff_t bytes = (ptrdiff_t)tit_layout_bytes(layout);
    const ptrdiff_t along = t.flip_x ? -bytes : bytes;
    const ptrdiff_t down = t.flip_y ? -(ptrdiff_t)stride : (ptrdiff_t)stride;
    tit_output out = {
        .origin = pixels,
        .step_x = t.swap ? down : along,
        .step_y = t.swap ? along : down,
        .layout = layout,
        .area = {.left = t.swap ? top : left,
                 .top = t.swap ? left : top,
                 .width = t.swap ? rectangle.height : rectangle.width,
                 .height = t.swap ? rectangle.width : rectangle.height},
        .colours = picture->colours,
        .colour_scale = 255 / ((1 << picture->depth) - 1),
        .alpha = TIT_NO_ALPHA,
    };
    out.origin += t.flip_x ? (ptrdiff_t)(rectangle.width - 1U) * bytes : 0;
    out.origin += t.flip_y ? (ptrdiff_t)(rectangle.height - 1U) * (ptrdiff_t)stride : 0;
    if (picture->alpha != TIT_NO_ALPHA && (layout == TITELLUS_RGBA || layout == TITELLUS_BGRA)) {
        out.alpha = (int32_t)picture->colours + picture->alpha;
        out.alpha_scale = 255 / ((1 << picture->extra_depths[picture->alpha]) - 1);
    }
    return out;
}

/* What a sample shows is kept between 0 and the largest one. */
static inline uint8_t to_byte(int32_t sample, int32_t scale) {
    const int32_t most = 255 / scale;
    return (uint8_t)(((sample < 0) ? 0 : (sample > most) ? most : sample) * scale);
}

typedef struct sample_row {
    const int32_t *red;
    const int32_t *green;
    const int32_t *blue;
    const int32_t *alpha; /* or null */
} sample_row;

static void write_row(const tit_output *o, const sample_row *row, uint8_t *to, uint32_t width) {
    const bool is_bgr = o->layout == TITELLUS_BGRA || o->layout == TITELLUS_BGRX;
    const int32_t *first = is_bgr ? row->blue : row->red;
    const int32_t *third = is_bgr ? row->red : row->blue;
    for (uint32_t x = 0; x < width; ++x) {
        uint8_t *pixel = to + (ptrdiff_t)x * o->step_x;
        pixel[0] = to_byte(first[x], o->colour_scale);
        pixel[1] = to_byte(row->green[x], o->colour_scale);
        pixel[2] = to_byte(third[x], o->colour_scale);
        if (o->layout != TITELLUS_RGB) {
            pixel[3] = (row->alpha != NULL) ? to_byte(row->alpha[x], o->alpha_scale) : 255U;
        }
    }
}

void tit_output_write(const tit_output *output, const tit_plane *planes, uint32_t from_left, uint32_t from_top,
                      tit_area area) {
    uint8_t *to = output->origin + (ptrdiff_t)(area.left - output->area.left) * output->step_x +
                  (ptrdiff_t)(area.top - output->area.top) * output->step_y;
    const tit_plane *green = &planes[(output->colours == 3U) ? 1U : 0U];
    const tit_plane *blue = &planes[(output->colours == 3U) ? 2U : 0U];
    for (uint32_t y = 0; y < area.height; ++y) {
        const size_t at = from_top + y;
        const sample_row row = {
            .red = planes[0].data + at * planes[0].stride + from_left,
            .green = green->data + at * green->stride + from_left,
            .blue = blue->data + at * blue->stride + from_left,
            .alpha = (output->alpha == TIT_NO_ALPHA)
                         ? NULL
                         : planes[output->alpha].data + at * planes[output->alpha].stride + from_left,
        };
        write_row(output, &row, to + (ptrdiff_t)y * output->step_y, area.width);
    }
}
