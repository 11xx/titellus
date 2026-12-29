#include "draw_page.h"
#include "read_header.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"

enum {
    LETTERS = 40,
    LETTER_WIDTH = 9,
    LETTER_HEIGHT = 14,
};

typedef struct page {
    titellus_picture picture;
    uint8_t *pixels;
    uint32_t random;
    uint32_t ground;
    uint8_t letters[LETTERS][LETTER_HEIGHT][LETTER_WIDTH]; /* how much of each pixel is covered, 0 to 4 */
} page;

typedef struct box {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} box;

static uint32_t next(page *p) {
    p->random ^= p->random << 13U;
    p->random ^= p->random >> 17U;
    p->random ^= p->random << 5U;
    return p->random;
}

static uint32_t below(page *p, uint32_t limit) {
    return (uint32_t)((uint64_t)next(p) * limit >> 32U);
}

static uint32_t bytes_of(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

static void set(page *p, uint32_t x, uint32_t y, uint32_t colour) {
    const titellus_picture *v = &p->picture;
    if (x >= v->width || y >= v->height) {
        return;
    }
    uint8_t *to = p->pixels + y * v->stride + (size_t)x * bytes_of(v->layout);
    const bool swapped = v->layout == TITELLUS_BGRA || v->layout == TITELLUS_BGRX || v->layout == TITELLUS_BGR;
    to[swapped ? 2 : 0] = (uint8_t)colour;
    to[1] = (uint8_t)(colour >> 8U);
    to[swapped ? 0 : 2] = (uint8_t)(colour >> 16U);
    if (v->layout == TITELLUS_RGBA || v->layout == TITELLUS_BGRA) {
        to[3] = (uint8_t)(colour >> 24U);
    }
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t part) {
    uint32_t sum = 0;
    for (uint32_t c = 0; c < 32U; c += 8U) {
        sum |= ((a >> c & 255U) * (4U - part) + (b >> c & 255U) * part) / 4U << c;
    }
    return sum;
}

static uint32_t any_colour(page *p) {
    return next(p) | 0xFF000000U;
}

static box any_box(page *p, uint32_t most) {
    const titellus_picture *v = &p->picture;
    return (box){
        .x = below(p, v->width),
        .y = below(p, v->height),
        .width = 1U + below(p, (v->width < most) ? v->width : most),
        .height = 1U + below(p, (v->height < most) ? v->height : most),
    };
}

static void draw_text(page *p) {
    const box b = any_box(p, 700U);
    const uint32_t ink = any_colour(p);
    const uint32_t ground = p->ground;
    const uint32_t step = LETTER_HEIGHT + below(p, 5U);
    const uint32_t letters = 1U + below(p, LETTERS);
    for (uint32_t y = b.y; y < b.y + b.height; y += step) {
        for (uint32_t x = b.x; x < b.x + b.width; x += 5U + below(p, 5U)) {
            const uint32_t letter = below(p, letters);
            for (uint32_t i = 0; below(p, 6U) != 0U && i < LETTER_WIDTH * LETTER_HEIGHT; ++i) {
                const uint32_t cover = p->letters[letter][i / LETTER_WIDTH][i % LETTER_WIDTH];
                if (cover != 0U) {
                    set(p, x + i % LETTER_WIDTH, y + i / LETTER_WIDTH, mix(ground, ink, cover));
                }
            }
        }
    }
}

typedef enum filling {
    FILL_EVEN,
    FILL_SLOPE,
    FILL_NOISE,
    FILL_WAVES,
    FILL_FEW, /* noise of a few colours */
    FILL_TILES,
    FILL_DOTS, /* as many separate marks as there is room for */
    FILL_CLEAR, /* alpha changes too */
    FILLINGS,
} filling;

static void fill(page *p, box b, filling kind) {
    const uint32_t a = any_colour(p);
    const uint32_t c = any_colour(p);
    const uint32_t few = 1U + below(p, 400U);
    uint32_t colours[401];
    for (uint32_t i = 0; i <= few; ++i) {
        colours[i] = any_colour(p);
    }
    for (uint32_t y = 0; y < b.height; ++y) {
        for (uint32_t x = 0; x < b.width; ++x) {
            uint32_t colour = a;
            if (kind == FILL_SLOPE) {
                colour = (a + (x / 3U + y) * 0x010101U) | 0xFF000000U;
            } else if (kind == FILL_NOISE) {
                colour = next(p) | 0xFF000000U;
            } else if (kind == FILL_WAVES) {
                const uint32_t wave = (x * x / 97U + y * y / 61U) & 127U;
                colour = 0xFF000000U | (wave + (next(p) & 7U)) * 0x010101U;
            } else if (kind == FILL_FEW) {
                colour = colours[below(p, few) * below(p, 8U) / 7U];
            } else if (kind == FILL_TILES) {
                colour = ((x / 7U ^ y / 5U) & 1U) != 0U ? a : c;
            } else if (kind == FILL_DOTS) {
                colour = ((x & y & 1U) != 0U) ? a : p->ground;
            } else if (kind == FILL_CLEAR) {
                colour = (a & 0xFFFFFFU) | ((x * 2U + y) & 255U) << 24U;
            }
            set(p, b.x + x, b.y + y, colour);
        }
    }
}

/* Puts the picture on a clear ground: a soft shadow around it, which ends its rows and columns, and round corners. */
static void add_shadow(page *p) {
    const titellus_picture *v = &p->picture;
    const uint32_t margin = 1U + below(p, 60U);
    const uint32_t radius = below(p, 20U);
    const uint32_t shade = below(p, 256U);
    for (uint32_t y = 0; y < v->height; ++y) {
        const uint32_t to_row = (y < v->height - 1U - y) ? y : v->height - 1U - y;
        for (uint32_t x = 0; x < v->width; ++x) {
            const uint32_t to_column = (x < v->width - 1U - x) ? x : v->width - 1U - x;
            const uint32_t near = (to_row < to_column) ? to_row : to_column;
            const uint32_t both = to_row + to_column;
            if (near < margin) {
                set(p, x, y, near * shade / margin << 24U);
            } else if (both < 2U * margin + radius) {
                set(p, x, y, (p->ground & 0xFFFFFFU) | (both - 2U * margin) * 255U / radius << 24U);
            }
        }
    }
}

static uint32_t any_side(page *p, uint32_t most) {
    static const uint32_t edges[] = {1U, 2U, 63U, 64U, 65U, 127U, 128U, 129U, 255U, 256U, 257U, 1023U, 1024U, 1025U};
    const uint32_t side = (below(p, 3U) == 0U) ? edges[below(p, sizeof edges / sizeof *edges)] : 1U + below(p, most);
    return (side > most) ? most : side;
}

/* Begins a picture with pixels of any kind: what nobody may look at is left like this. */
static page *open_page(uint32_t seed) {
    page *p = calloc(1, sizeof *p);
    CHECK(p != NULL);
    p->random = seed * 0x9E3779B1U | 1U;
    for (uint32_t i = 0; i < 8U; ++i) {
        (void)next(p);
    }
    return p;
}

static void reserve_pixels(page *p) {
    titellus_picture *v = &p->picture;
    v->stride = (size_t)v->width * bytes_of(v->layout) + below(p, 3U) * 13U;
    p->pixels = malloc(v->stride * v->height);
    CHECK(p->pixels != NULL);
    v->pixels = p->pixels;
    for (size_t i = 0; i < v->stride * v->height; ++i) {
        p->pixels[i] = (uint8_t)next(p);
    }
}

static titellus_picture close_page(page *p) {
    const titellus_picture done = p->picture;
    free(p);
    return done;
}

titellus_picture draw_page(uint32_t seed, uint32_t most_side) {
    page *p = open_page(seed);
    titellus_picture *v = &p->picture;
    v->width = any_side(p, most_side);
    v->height = any_side(p, most_side);
    v->layout = (titellus_layout)below(p, TITELLUS_BGR + 1U);
    reserve_pixels(p);
    for (uint32_t i = 0; i < LETTERS * LETTER_HEIGHT * LETTER_WIDTH; ++i) {
        const uint32_t cover = below(p, 9U);
        p->letters[i / (LETTER_HEIGHT * LETTER_WIDTH)][i / LETTER_WIDTH % LETTER_HEIGHT][i % LETTER_WIDTH] =
            (uint8_t)((cover > 4U) ? 0U : cover);
    }
    p->ground = (below(p, 8U) == 0U) ? next(p) : any_colour(p);
    for (uint32_t y = 0; y < v->height; ++y) {
        for (uint32_t x = 0; x < v->width; ++x) {
            set(p, x, y, p->ground);
        }
    }
    const uint32_t parts = below(p, 7U);
    for (uint32_t i = 0; i < parts; ++i) {
        if (below(p, 2U) == 0U) {
            draw_text(p);
        } else {
            fill(p, any_box(p, (below(p, 3U) == 0U) ? most_side : 200U), (filling)below(p, FILLINGS));
        }
    }
    if ((v->layout == TITELLUS_RGBA || v->layout == TITELLUS_BGRA) && below(p, 3U) == 0U) {
        add_shadow(p);
    }
    return close_page(p);
}

/* How many of some random bits are set, which is seldom far from half of them. */
static uint32_t count_bits(page *p, uint32_t bits) {
    return (uint32_t)__builtin_popcount(next(p) >> (32U - bits));
}

/* Large waves, on which the noise and the colours change from place to place. */
static uint32_t photograph_colour(page *p, uint32_t x, uint32_t y, const uint32_t waves[3]) {
    const uint32_t place = (x / 90U + y / 70U * 5U + waves[0]) % 11U;
    const uint32_t light = (x * waves[0] / 64U + y * waves[1] / 64U + (x * y >> 9U)) & 511U;
    const uint32_t level = ((light < 256U) ? light : 511U - light) * 3U / 4U + count_bits(p, 1U + 3U * place);
    const bool is_odd = place == 9U && below(p, 200U) == 0U;
    uint32_t colour = 0;
    for (uint32_t c = 0; c < 3U; ++c) {
        const uint32_t tint = (((x * c + y * waves[2]) >> 7U & 31U) * c / 2U) + count_bits(p, 1U + place / 2U);
        colour |= (is_odd ? next(p) & 255U : level + tint) << 8U * c;
    }
    return colour | 0xFF000000U;
}

titellus_picture draw_photograph(uint32_t seed, uint32_t most_side) {
    enum { LEAST_SIDE = 520 };
    page *p = open_page(seed);
    titellus_picture *v = &p->picture;
    v->width = LEAST_SIDE + below(p, most_side - LEAST_SIDE + 1U);
    v->height = LEAST_SIDE + below(p, most_side - LEAST_SIDE + 1U);
    if (below(p, 3U) == 0U) {
        v->width = v->width / 256U * 256U + below(p, 3U);
        v->height = v->height / 256U * 256U + 1U;
    }
    v->layout = (below(p, 2U) == 0U) ? TITELLUS_RGB : TITELLUS_BGRX;
    reserve_pixels(p);
    const uint32_t waves[3] = {1U + below(p, 60U), 1U + below(p, 60U), below(p, 4U)};
    for (uint32_t y = 0; y < v->height; ++y) {
        for (uint32_t x = 0; x < v->width; ++x) {
            set(p, x, y, photograph_colour(p, x, y, waves));
        }
    }
    return close_page(p);
}

void page_pixel(const titellus_picture *picture, uint32_t x, uint32_t y, uint8_t rgba[4]) {
    const uint8_t *from = picture->pixels + y * picture->stride + (size_t)x * bytes_of(picture->layout);
    const bool swapped =
        picture->layout == TITELLUS_BGRA || picture->layout == TITELLUS_BGRX || picture->layout == TITELLUS_BGR;
    rgba[0] = from[swapped ? 2 : 0];
    rgba[1] = from[1];
    rgba[2] = from[swapped ? 0 : 2];
    rgba[3] = (picture->layout == TITELLUS_RGBA || picture->layout == TITELLUS_BGRA) ? from[3] : 255U;
}

uint32_t count_frames(const uint8_t *file, size_t size) {
    tit_guard guard;
    tit_guard_init(&guard, SIZE_MAX, NULL);
    tit_guard_start(&guard, UINT32_MAX);
    tit_in in = tit_in_open(file, size);
    tit_picture_header picture;
    CHECK(tit_picture_header_read(&in, &picture) == TITELLUS_OK);
    uint64_t at = (uint64_t)(tit_in_place(&in) - file);
    uint32_t count = 0;
    for (bool is_last = false; !is_last; ++count) {
        tit_frame_header frame;
        CHECK(tit_frame_header_read(&guard, &picture, file, size, &at, false, &frame) == TITELLUS_OK);
        is_last = frame.is_last;
        tit_frame_header_close(&guard, &frame);
    }
    return count;
}
