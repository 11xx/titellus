#include "deep_page.h"

#include <string.h>

#include "check.h"
#include "draw_page.h"

bool deep_is_wide(titellus_layout layout) {
    return layout >= TITELLUS_RGB16;
}

bool deep_is_grey(titellus_layout layout) {
    return layout == TITELLUS_GREY || layout == TITELLUS_GREY_ALPHA || layout >= TITELLUS_GREY16;
}

bool deep_has_alpha(titellus_layout layout) {
    static const titellus_layout with_alpha[] = {TITELLUS_RGBA,   TITELLUS_BGRA,   TITELLUS_GREY_ALPHA,
                                                 TITELLUS_RGBA16, TITELLUS_BGRA16, TITELLUS_GREY_ALPHA16};
    for (size_t i = 0; i < sizeof with_alpha / sizeof *with_alpha; ++i) {
        if (with_alpha[i] == layout) {
            return true;
        }
    }
    return false;
}

uint32_t deep_samples(titellus_layout layout) {
    if (deep_is_grey(layout)) {
        return deep_has_alpha(layout) ? 2U : 1U;
    }
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR || layout == TITELLUS_RGB16) ? 3U : 4U;
}

/* Which channel a sample of a pixel is. */
static uint32_t channel_at(titellus_layout layout, uint32_t sample) {
    if (deep_is_grey(layout)) {
        return (sample == 0U) ? 1U : 3U;
    }
    const bool is_swapped =
        layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR || layout == TITELLUS_BGRA16;
    return (is_swapped && sample < 3U) ? 2U - sample : sample;
}

static uint32_t deepen(uint32_t sample, uint32_t most, deep_curve curve, uint32_t *random) {
    const uint32_t rounded = (sample * most + 127U) / 255U;
    switch (curve) {
    case DEEP_EVEN:
        return sample * (most / 255U);
    case DEEP_ROUNDED:
        return rounded;
    case DEEP_BENT:
        return (uint32_t)((uint64_t)rounded * rounded / most);
    case DEEP_NOISY:
        *random = *random * 1664525U + 1013904223U;
        return (sample == 255U) ? most : rounded + (*random >> 20U) % (most / 255U);
    }
    return 0U;
}

titellus_picture deepen_page(const titellus_picture *page, titellus_layout layout, uint32_t bits, deep_curve curve) {
    const uint32_t samples = deep_samples(layout);
    const uint32_t sample_bytes = deep_is_wide(layout) ? 2U : 1U;
    const size_t stride = (size_t)page->width * samples * sample_bytes + page->height % 4U;
    const uint32_t most = (1U << bits) - 1U;
    uint32_t random = page->width + page->height;
    uint8_t *pixels = malloc(stride * page->height);
    CHECK(pixels != NULL);
    for (uint32_t y = 0; y < page->height; ++y) {
        uint8_t *to = pixels + y * stride;
        for (uint32_t x = 0; x < page->width; ++x) {
            uint8_t rgba[4];
            page_pixel(page, x, y, rgba);
            for (uint32_t i = 0; i < samples; ++i, to += sample_bytes) {
                const uint32_t channel = channel_at(layout, i);
                const deep_curve own = (channel == 3U && curve == DEEP_NOISY) ? DEEP_ROUNDED : curve;
                const uint16_t sample = (uint16_t)deepen(rgba[channel], most, own, &random);
                if (sample_bytes == 2U) {
                    memcpy(to, &sample, sizeof sample);
                } else {
                    *to = (uint8_t)sample;
                }
            }
        }
    }
    return (titellus_picture){
        .pixels = pixels,
        .stride = stride,
        .width = page->width,
        .height = page->height,
        .layout = layout,
        .bits = deep_is_wide(layout) ? bits : 0U,
    };
}

void deep_pixel(const uint8_t *pixels, size_t stride, titellus_layout layout, uint32_t most, uint32_t x, uint32_t y,
                uint32_t rgba[4]) {
    const uint32_t samples = deep_samples(layout);
    const uint32_t bytes = deep_is_wide(layout) ? 2U : 1U;
    const uint8_t *from = pixels + y * stride + (size_t)x * samples * bytes;
    rgba[3] = most;
    for (uint32_t i = 0; i < samples; ++i, from += bytes) {
        uint16_t sample = *from;
        if (bytes == 2U) {
            memcpy(&sample, from, sizeof sample);
        }
        const uint32_t channel = channel_at(layout, i);
        if (channel < 3U || deep_has_alpha(layout)) {
            rgba[channel] = sample;
        }
    }
    if (deep_is_grey(layout)) {
        rgba[0] = rgba[2] = rgba[1];
    }
}

void make_profile(uint8_t *to, uint32_t size, bool is_grey) {
    enum { HEADER = 128 };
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
    memcpy(to + 16, is_grey ? "GRAY" : "RGB ", 4U);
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
