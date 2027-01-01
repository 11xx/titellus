#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "grid.h"
#include "scan.h"
#include "titellus.h"

/*
 * Terminals made up from a number: letters in cells, in some colours and on some grounds, with panes, bars, pictures
 * and spoilt pixels, any of them or none. All have to come back as they were. Of those that are plain, most have to be
 * seen as a grid. Others come from the arguments: the first number, and how many.
 */
enum {
    TERMINALS = 200,
    GLYPHS = 40,
    WORDS = 120,
    WORD_LENGTH = 9,
    COLOURS = 6,
    MOST_GAP = 40, /* bytes between rows */
};

typedef struct terminal {
    uint32_t random;
    titellus_picture picture;
    uint8_t *pixels;
    uint32_t bytes;
    titellus_rectangle window; /* what can be drawn on */
    uint32_t cell_width;
    uint32_t cell_height;
    uint8_t *glyphs; /* how much of each pixel is ink, in eighths */
    uint8_t words[WORDS][WORD_LENGTH]; /* 0 behind the last letter */
    uint32_t inks[COLOURS];
    uint32_t grounds[COLOURS];
    bool is_plain;
} terminal;

static uint32_t below(terminal *t, uint32_t limit) {
    t->random = t->random * 1664525U + 1013904223U;
    return (t->random >> 8U) % limit;
}

static uint32_t any_colour(terminal *t) {
    return below(t, 1U << 12U) | below(t, 1U << 12U) << 12U;
}

static void set(terminal *t, uint32_t x, uint32_t y, uint32_t colour) {
    if (x < t->window.left || x - t->window.left >= t->window.width || y < t->window.top ||
        y - t->window.top >= t->window.height) {
        return;
    }
    uint8_t *to = t->pixels + y * t->picture.stride + (size_t)x * t->bytes;
    to[0] = (uint8_t)colour;
    to[1] = (uint8_t)(colour >> 8U);
    to[2] = (uint8_t)(colour >> 16U);
    if (t->bytes == 4U) {
        const bool has_alpha = t->picture.layout == TITELLUS_RGBA || t->picture.layout == TITELLUS_BGRA;
        to[3] = has_alpha ? 255U : (uint8_t)below(t, 256U); /* or a byte that has no meaning */
    }
}

static void fill(terminal *t, titellus_rectangle r, uint32_t colour) {
    for (uint32_t y = r.top; y < r.top + r.height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width; ++x) {
            set(t, x, y, colour);
        }
    }
}

/* Letters of some strokes down and across. They leave a column blank between them, or run into each other. */
static void make_font(terminal *t) {
    const size_t size = (size_t)t->cell_width * t->cell_height;
    t->glyphs = calloc(GLYPHS, size);
    CHECK(t->glyphs != NULL);
    const uint32_t first = (below(t, 4U) != 0U) ? 1U : 0U;
    const bool is_smooth = below(t, 2U) == 0U;
    for (uint32_t g = 0; g < GLYPHS; ++g) {
        uint8_t *own = t->glyphs + g * size;
        for (uint32_t i = 0; i < 5U; ++i) {
            const uint32_t x = first + below(t, t->cell_width - first);
            const uint32_t y = 2U + below(t, t->cell_height - 4U);
            const uint32_t length = t->cell_width / 2U + below(t, t->cell_height / 2U);
            for (uint32_t k = 0; k < length; ++k) {
                const uint32_t across = (i < 2U) ? 0U : k;
                const uint32_t down = (i < 2U) ? k : 0U;
                if (x + across < t->cell_width && y + down < t->cell_height - 1U) {
                    own[(size_t)(y + down) * t->cell_width + x + across] =
                        (uint8_t)(is_smooth ? 1U + below(t, 8U) : 8U);
                }
            }
        }
    }
    for (uint32_t w = 0; w < WORDS; ++w) {
        const uint32_t length = 1U + below(t, WORD_LENGTH - 1U);
        for (uint32_t i = 0; i < length; ++i) {
            t->words[w][i] = (uint8_t)(1U + below(t, 1U + below(t, GLYPHS - 1U))); /* some more often than others */
        }
    }
}

static void put_letter(terminal *t, uint32_t left, uint32_t top, uint32_t glyph, uint32_t ink, uint32_t ground) {
    const uint8_t *cover = t->glyphs + (size_t)glyph * t->cell_width * t->cell_height;
    for (uint32_t y = 0; y < t->cell_height; ++y) {
        for (uint32_t x = 0; x < t->cell_width; ++x) {
            const uint32_t part = *cover++;
            uint32_t colour = 0;
            for (uint32_t c = 0; c < 24U; c += 8U) {
                colour |= ((ink >> c & 255U) * part + (ground >> c & 255U) * (8U - part)) / 8U << c;
            }
            set(t, left + x, top + y, colour);
        }
    }
}

static void put_line(terminal *t, titellus_rectangle pane, uint32_t top) {
    const uint32_t columns = pane.width / t->cell_width;
    const uint32_t ground = t->grounds[(below(t, 12U) == 0U) ? below(t, COLOURS) : 0U];
    fill(t, (titellus_rectangle){.left = pane.left, .top = top, .width = pane.width, .height = t->cell_height}, ground);
    for (uint32_t c = below(t, 4U) * 4U; c < columns && below(t, 14U) != 0U; ++c) {
        const uint8_t *word = t->words[below(t, WORDS)];
        const uint32_t ink = t->inks[(below(t, 12U) == 0U) ? below(t, COLOURS) : 0U];
        const uint32_t own = (below(t, 30U) == 0U) ? t->grounds[below(t, COLOURS)] : ground;
        for (uint32_t i = 0; i < WORD_LENGTH && word[i] != 0U && c < columns; ++i, ++c) {
            put_letter(t, pane.left + c * t->cell_width, top, word[i], ink, own);
        }
    }
}

static void put_noise(terminal *t, titellus_rectangle r) {
    const uint32_t kinds = 1U + below(t, 200U);
    for (uint32_t y = r.top; y < r.top + r.height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width; ++x) {
            set(t, x, y, below(t, kinds) * 0x10305U + x + y);
        }
    }
}

/* Fills the window. */
static void put_panes(terminal *t) {
    const titellus_rectangle all = t->window;
    const uint32_t panes = 1U + below(t, 3U);
    const uint32_t each = all.width / panes;
    const uint32_t bar = (below(t, 3U) == 0U) ? below(t, 70U) : 0U;
    const uint32_t shift = below(t, t->cell_height);
    fill(t, all, t->grounds[0]);
    fill(t, (titellus_rectangle){.left = all.left, .top = all.top, .width = all.width, .height = bar}, any_colour(t));
    for (uint32_t i = 0; i < panes; ++i) {
        const uint32_t margin = below(t, 12U);
        const uint32_t left = all.left + i * each;
        const titellus_rectangle pane = {.left = left + margin, .width = each - margin - 2U};
        for (uint32_t y = bar + shift; y < all.height; y += t->cell_height) {
            put_line(t, pane, all.top + y); /* may be cut off below */
        }
        if (i > 0U) {
            const titellus_rectangle rule = {.left = left - 1U, .top = all.top, .width = 1U, .height = all.height};
            fill(t, rule, t->inks[0]);
        }
    }
}

/* On a wallpaper, which hangs together around the window and may take more than half of the picture. */
static void put_window(terminal *t) {
    const titellus_rectangle all = t->window;
    put_noise(t, all);
    t->window.width = all.width * (4U + below(t, 5U)) / 10U;
    t->window.height = all.height - 17U * (1U + below(t, 5U));
    t->window.left = below(t, all.width - t->window.width);
    t->window.top = below(t, all.height - t->window.height);
    put_panes(t);
    t->window = all;
}

static terminal draw_terminal(uint32_t seed) {
    terminal t = {.random = seed * 7919U};
    t.cell_width = 5U + below(&t, (below(&t, 4U) == 0U) ? 20U : 8U);
    t.cell_height = 10U + t.cell_width * 5U / 4U + below(&t, 6U);
    t.cell_height = (t.cell_height > t.cell_width * 3U) ? t.cell_width * 3U - 1U : t.cell_height;
    t.picture.width = 300U + below(&t, 1100U);
    t.picture.height = 250U + below(&t, 800U);
    t.picture.layout = (titellus_layout)below(&t, TITELLUS_BGR + 1U);
    t.bytes = (t.picture.layout == TITELLUS_RGB || t.picture.layout == TITELLUS_BGR) ? 3U : 4U;
    t.picture.stride = (size_t)t.picture.width * t.bytes + below(&t, MOST_GAP);
    t.pixels = malloc(t.picture.stride * t.picture.height);
    CHECK(t.pixels != NULL);
    t.picture.pixels = t.pixels;
    memset(t.pixels, 0xA5, t.picture.stride * t.picture.height);
    for (uint32_t i = 0; i < COLOURS; ++i) {
        t.inks[i] = any_colour(&t);
        t.grounds[i] = any_colour(&t);
    }
    make_font(&t);
    t.window = (titellus_rectangle){.width = t.picture.width, .height = t.picture.height};
    t.is_plain = below(&t, 2U) == 0U;
    if (t.is_plain || below(&t, 2U) == 0U) {
        put_panes(&t);
    } else {
        put_window(&t);
    }
    if (!t.is_plain) {
        for (uint32_t i = below(&t, 3U); i > 0U; --i) {
            const uint32_t left = below(&t, t.picture.width);
            const uint32_t top = below(&t, t.picture.height);
            const uint32_t width = 1U + below(&t, 260U);
            put_noise(&t, (titellus_rectangle){.left = left, .top = top, .width = width, .height = width / 2U});
        }
        for (uint32_t i = below(&t, 2U) * below(&t, 300U); i > 0U; --i) {
            set(&t, below(&t, t.picture.width), below(&t, t.picture.height), any_colour(&t));
        }
    }
    free(t.glyphs);
    t.glyphs = NULL;
    return t;
}

static void check_pixels(const terminal *t, const uint8_t *pixels) {
    const uint32_t ignored = (t->picture.layout == TITELLUS_RGBX || t->picture.layout == TITELLUS_BGRX) ? 3U : 4U;
    for (uint32_t y = 0; y < t->picture.height; ++y) {
        const uint8_t *want = t->pixels + y * t->picture.stride;
        const uint8_t *got = pixels + y * (size_t)t->picture.width * t->bytes;
        for (size_t i = 0; i < (size_t)t->picture.width * t->bytes; ++i) {
            CHECK(got[i] == want[i] || (t->bytes == 4U && i % 4U == ignored));
        }
    }
}

/* Whatever the number of threads, the file is the same and gives back the picture. */
static void check_file(const terminal *t) {
    uint8_t *first = NULL;
    size_t first_size = 0;
    const size_t stride = (size_t)t->picture.width * t->bytes;
    uint8_t *pixels = malloc(stride * t->picture.height);
    CHECK(pixels != NULL);
    for (uint32_t threads = 1; threads < 5U; threads += 3U) {
        const titellus_options options = {.threads = threads};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&t->picture, &options, &file, &size) == TITELLUS_OK);
        CHECK(titellus_read(file, size, &options, t->picture.layout, pixels, stride) == TITELLUS_OK);
        check_pixels(t, pixels);
        CHECK(first == NULL || (size == first_size && memcmp(first, file, size) == 0));
        titellus_free(first);
        first = file;
        first_size = size;
    }
    titellus_free(first);
    free(pixels);
}

static bool is_grid(const terminal *t) {
    const tit_view view = {
        .pixels = t->pixels,
        .stride = t->picture.stride,
        .width = t->picture.width,
        .height = t->picture.height,
        .bytes = t->bytes,
        .ignored = 0xFF000000U,
    };
    tit_maps maps = {.words = tit_row_words(view.width), .height = view.height};
    maps.like_left = malloc(maps.words * view.height * sizeof(uint64_t));
    maps.like_up = malloc(maps.words * view.height * sizeof(uint64_t));
    CHECK(maps.like_left != NULL && maps.like_up != NULL);
    for (uint32_t y = 0; y < view.height; ++y) {
        tit_scan_row(&view, y, NULL, maps.like_left + y * maps.words, maps.like_up + y * maps.words);
    }
    tit_pool *pool = tit_pool_open(1U, 1U, NULL);
    CHECK(pool != NULL);
    tit_grid grid = {0};
    CHECK(tit_find_grid(&grid, pool, &maps, &view));
    const bool is_taken = grid.is_taken;
    tit_free_grid(&grid);
    tit_pool_close(pool);
    free(maps.like_left);
    free(maps.like_up);
    return is_taken;
}

int main(int count, char **arguments) {
    const uint32_t first = (count > 1) ? (uint32_t)strtoul(arguments[1], NULL, 10) : 1U;
    const uint32_t terminals = (count > 2) ? (uint32_t)strtoul(arguments[2], NULL, 10) : TERMINALS;
    uint32_t plain = 0;
    uint32_t seen = 0;
    uint32_t others = 0;
    for (uint32_t i = 0; i < terminals; ++i) {
        const terminal t = draw_terminal(first + i);
        const bool is_taken = is_grid(&t);
        plain += t.is_plain ? 1U : 0U;
        seen += (t.is_plain && is_taken) ? 1U : 0U;
        others += (!t.is_plain && is_taken) ? 1U : 0U;
        if (terminals > TERMINALS) {
            fprintf(stderr, "\r%u: %u of %u plain ones and %u others are grids ", first + i, seen, plain, others);
        }
        check_file(&t);
        free(t.pixels);
    }
    if (terminals > TERMINALS) {
        fprintf(stderr, "\n");
    }
    CHECK(terminals < TERMINALS || (seen * 2U >= plain && others > 0U)); /* a few may be of any kind */
    return 0;
}
