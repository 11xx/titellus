#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"

/* Random pages are written, read back and compared, and writing ends in good order wherever it is stopped. */
enum {
    PAGES = 300,
    MOST_SIDE = 400,
    STOPPED_PAGES = 12,
    STOPPED_SIDE = 900,
    LARGE_PAGES = 6,
    LARGE_SIDE = 2300,
};

static void check_file(const titellus_picture *page, const uint8_t *file, size_t size, uint32_t threads) {
    titellus_info info;
    CHECK(titellus_read_info(file, size, &info) == TITELLUS_OK);
    CHECK(info.can_read && !info.has_other_colours && info.width == page->width && info.height == page->height);
    const size_t stride = (size_t)page->width * 4U;
    uint8_t *pixels = malloc(stride * page->height);
    CHECK(pixels != NULL);
    const titellus_options options = {.threads = threads};
    CHECK(titellus_read(file, size, &options, TITELLUS_RGBA, pixels, stride) == TITELLUS_OK);
    for (uint32_t y = 0; y < page->height; ++y) {
        for (uint32_t x = 0; x < page->width; ++x) {
            uint8_t rgba[4];
            page_pixel(page, x, y, rgba);
            CHECK(memcmp(rgba, pixels + y * stride + (size_t)x * 4U, 4) == 0);
        }
    }
    free(pixels);
}

/* The file must not depend on how many threads made it. */
static void check_pages(uint32_t first, uint32_t count, uint32_t most_side, uint32_t step) {
    for (uint32_t seed = first; seed < first + count; seed += step) {
        const titellus_picture page = draw_page(seed, most_side);
        uint8_t *files[2];
        size_t sizes[2];
        for (uint32_t i = 0; i < 2U; ++i) {
            const titellus_options options = {.threads = (i == 0U) ? 1U : 2U + seed % 7U};
            CHECK(titellus_write(&page, &options, &files[i], &sizes[i]) == TITELLUS_OK);
        }
        CHECK(sizes[0] == sizes[1] && memcmp(files[0], files[1], sizes[0]) == 0);
        check_file(&page, files[0], sizes[0], 1U + seed % 3U);
        titellus_free(files[0]);
        titellus_free(files[1]);
        free((void *)(uintptr_t)page.pixels);
    }
}

/* Each row has a colour of its own, up to more than one palette takes. */
static void check_many_colours(uint32_t height) {
    enum {
        WIDTH = 64,
    };
    const size_t stride = (size_t)WIDTH * 3U;
    uint8_t *pixels = malloc(stride * height);
    CHECK(pixels != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            uint8_t *to = pixels + y * stride + (size_t)x * 3U;
            to[0] = (uint8_t)y;
            to[1] = (uint8_t)(y >> 8U);
            to[2] = (uint8_t)(y >> 16U);
        }
    }
    const titellus_picture page = {
        .pixels = pixels, .stride = stride, .width = WIDTH, .height = height, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    check_file(&page, file, size, 2U);
    titellus_free(file);
    free(pixels);
}

/* Two marks wider than a piece can be, with the same hash, that differ in some pixels of their first column. */
static void check_equal_hashes(void) {
    enum {
        WIDTH = 384,
        HEIGHT = 320,
        MARK_WIDTH = 257,
        MARK_HEIGHT = 128,
    };
    uint8_t *pixels = calloc((size_t)WIDTH * HEIGHT, 3U);
    CHECK(pixels != NULL);
    for (uint32_t mark = 0; mark < 2U; ++mark) {
        for (uint32_t y = 0; y < MARK_HEIGHT; ++y) {
            uint8_t *row = pixels + ((size_t)(16U + 160U * mark + y) * WIDTH + 64U) * 3U;
            uint32_t ones = mark;
            for (uint32_t rest = y; rest != 0U; rest /= 2U) {
                ones += rest % 2U;
            }
            row[0] = (uint8_t)(160U + 40U * (ones % 2U));
            for (uint32_t x = 1; x < MARK_WIDTH; ++x) {
                row[(size_t)x * 3U] = (uint8_t)(40U + 80U * ((x / 8U + y / 8U) % 2U));
            }
        }
    }
    const titellus_picture page = {
        .pixels = pixels, .stride = (size_t)WIDTH * 3U, .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    check_file(&page, file, size, 1U);
    titellus_free(file);
    free(pixels);
}

/*
 * Changes of the alpha channel that lead a stream to the highest state there is, just where a number comes that is
 * certain. Such a number never makes a state give up bits.
 */
static void check_highest_state(void) {
    static const char changes[] = "2221222201212222120010021021220212211021222022211012220221102111001221111212111122"
                                  "1100002222122021112022";
    enum { WIDTH = sizeof changes - 1 };
    uint8_t rgba[WIDTH][4];
    uint8_t alpha = 0;
    for (uint32_t x = 0; x < WIDTH; ++x) {
        alpha = (uint8_t)(alpha + ((changes[x] == '2') ? 1U : (changes[x] == '1') ? 255U : 0U));
        rgba[x][0] = rgba[x][1] = rgba[x][2] = (uint8_t)((47U * x + 13U) % 198U);
        rgba[x][3] = alpha;
    }
    const titellus_picture page = {
        .pixels = rgba[0], .stride = sizeof rgba, .width = WIDTH, .height = 1U, .layout = TITELLUS_RGBA};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    check_file(&page, file, size, 1U);
    titellus_free(file);
}

/* An icon on a ground, 1,121 pixels wide, so that the maps go on for 31 behind each row. Those are no marks. */
static void check_icon(uint32_t clear, bool stripes, size_t enough) {
    enum { WIDTH = 1121, HEIGHT = 61, STRIPES = 130 };
    static uint8_t rgba[HEIGHT][WIDTH][4];
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint8_t alpha = (x < clear) ? (uint8_t)(37U * x + 53U * y + 17U * x * y) : 255U;
            const uint8_t ground[4] = {213U, 177U, 13U, alpha};
            const uint8_t last[4] = {19U, 251U, 87U, 255U};
            const bool mark = stripes ? x >= WIDTH - 5U * STRIPES && x % 5U >= 3U && y % 8U != 1U : x + 1U == WIDTH;
            memcpy(rgba[y][x], mark ? last : ground, sizeof ground);
        }
    }
    const titellus_picture page = {
        .pixels = rgba[0][0], .stride = sizeof rgba[0], .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGBA};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    CHECK(size < enough);
    check_file(&page, file, size, 1U);
    titellus_free(file);
}

/* An empty table of small cells, clear at its borders. Its rules are one drawing, not hundreds of words. */
static void check_table(void) {
    enum { WIDTH = 1000, HEIGHT = 700, ACROSS = 31, DOWN = 17, HEAD = 3 * DOWN, FADE = 16, ENOUGH = 4000 };
    static uint8_t rgba[HEIGHT][WIDTH][4];
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint8_t shade = (x % ACROSS == 0U || y % DOWN == 0U) ? 192U : (y < HEAD) ? 230U : 255U;
            const uint32_t edge = (x < WIDTH - 1U - x) ? x : WIDTH - 1U - x;
            const uint8_t pixel[4] = {shade, shade, shade, (edge < FADE) ? (uint8_t)(edge * 16U) : 255U};
            memcpy(rgba[y][x], pixel, sizeof pixel);
        }
    }
    const titellus_picture page = {
        .pixels = rgba[0][0], .stride = sizeof rgba[0], .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGBA};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    CHECK(size < ENOUGH);
    check_file(&page, file, size, 2U);
    titellus_free(file);
}

/*
 * Patterns that repeat, of which a small part tells all: dotted paper, tiles of a noisy ramp, and rows of their own.
 * And a table of heat in small tiles, which takes several times as much as a page.
 */
static void check_patterns(void) {
    enum { SIDE = 512, APART = 16, ACROSS = 32, DOWN = 32, ODD = 17, DOTS = 0, RAMP, ROWS, TILES, KINDS };
    static const size_t enough[KINDS] = {600, 14000, 40000, 6000};
    static uint8_t rgba[SIDE][SIDE][4];
    for (uint32_t kind = 0; kind < KINDS; ++kind) {
        uint32_t random = 7U;
        uint8_t tile[DOWN][ACROSS];
        for (uint32_t i = 0; i < DOWN * ACROSS; ++i) {
            random = random * 1664525U + 1013904223U;
            tile[i / ACROSS][i % ACROSS] = (uint8_t)(random >> 24U);
        }
        for (uint32_t y = 0; y < SIDE; ++y) {
            for (uint32_t x = 0; x < SIDE; ++x) {
                const int32_t dx = (int32_t)(x % APART) - APART / 2;
                const int32_t dy = (int32_t)(y % APART) - APART / 2;
                const uint8_t dot = (dx * dx + dy * dy <= 5) ? 90U : 255U;
                const uint8_t ramp = (uint8_t)(4U * (x % ACROSS) + 2U * (y % DOWN) + tile[y % DOWN][x % ACROSS] % 3U);
                const uint8_t tiled = (uint8_t)((x % ODD + ODD * y + 1U) * 2654435761U >> 24U);
                const uint8_t shade = (kind == DOTS) ? dot : (kind == RAMP) ? ramp : tiled;
                const uint8_t pixel[4] = {shade, shade, shade, (kind == RAMP) ? 128U : 255U};
                const uint8_t heat = (uint8_t)(y / 18U + ((x / 3U * 7919U + y / 9U * 104729U) * 2654435761U >> 28U));
                const uint8_t hot[4] = {(uint8_t)(4U * heat), (uint8_t)(250U - 4U * heat), (uint8_t)(90U + heat), 255U};
                memcpy(rgba[y][x], (kind == TILES) ? hot : pixel, sizeof pixel);
            }
        }
        const titellus_picture page = {
            .pixels = rgba[0][0], .stride = sizeof rgba[0], .width = SIDE, .height = SIDE, .layout = TITELLUS_RGBA};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
        CHECK(size < enough[kind]);
        check_file(&page, file, size, 2U);
        titellus_free(file);
    }
}

/* A table of heat in small tiles, which takes several times as much as a page. Returns the size of its file. */
static size_t write_heat(uint32_t width, uint32_t height) {
    uint8_t *rgb = malloc((size_t)width * height * 3U);
    CHECK(rgb != NULL);
    for (uint32_t i = 0; i < width * height; ++i) {
        const uint32_t x = i % width;
        const uint32_t y = i / width;
        const uint32_t heat = (y / 18U + ((x / 3U * 7919U + y / 9U * 104729U) * 2654435761U >> 28U)) % 61U;
        memcpy(rgb + (size_t)i * 3U,
               (const uint8_t[3]){(uint8_t)(4U * heat), (uint8_t)(250U - 4U * heat), (uint8_t)heat}, 3U);
    }
    const titellus_picture page = {
        .pixels = rgb, .stride = (size_t)width * 3U, .width = width, .height = height, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    check_file(&page, file, size, 1U);
    titellus_free(file);
    free(rgb);
    return size;
}

/* Pages of up to 2^20 pixels are tried in one piece too, and larger ones are not. */
static void check_two_ways(void) {
    enum { SIDE = 1024 };
    const size_t tried = write_heat(SIDE, SIDE);
    const size_t untried = write_heat(SIDE + 1U, SIDE);
    CHECK(tried * 10U < untried * 9U);
}

/* What a picture without ground shows. */
typedef enum filling {
    WAVES, /* smooth and of few colours, like a button */
    HILLS, /* smooth and of many, like a photograph */
} filling;

/* Opaque pictures that are uneven nearly everywhere are written in one piece, and in the way that suits them. */
static void check_one_piece(filling kind, size_t enough) {
    enum { WIDTH = 400, HEIGHT = 150 };
    uint8_t *rgb = malloc((size_t)WIDTH * HEIGHT * 3U);
    CHECK(rgb != NULL);
    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
        const uint32_t x = i % WIDTH;
        const uint32_t y = i / WIDTH;
        const uint32_t wave = (x * x / 97U + 3U * y) % 64U;
        const uint32_t hill = (x * x / 400U + y * y / 90U + x * y / 211U) % 160U;
        const uint32_t grain = (i * 2654435761U >> 20U) % 7U;
        const uint8_t waves[3] = {(uint8_t)(190U + wave), (uint8_t)(120U + 2U * wave), (uint8_t)(40U + wave / 2U)};
        const uint8_t hills[3] = {(uint8_t)(hill + grain), (uint8_t)(hill / 2U + y + grain), (uint8_t)(x / 2U + grain)};
        memcpy(rgb + (size_t)i * 3U, (kind == WAVES) ? waves : hills, 3U);
    }
    const titellus_picture picture = {
        .pixels = rgb, .stride = (size_t)WIDTH * 3U, .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
    CHECK(count_frames(file, size) == 1U && size < enough);
    check_file(&picture, file, size, 4U);
    titellus_free(file);
    free(rgb);
}

/*
 * Columns of single pixels that go down in step, so close together that the boxes of the words cover each pixel many
 * times. Such a picture is written in one piece.
 */
static void check_tangle(void) {
    enum { SIDE = 1024, BAND = 128, APART = 8, SLANT = 32 };
    uint8_t *pixels = calloc((size_t)SIDE * SIDE, 3U);
    CHECK(pixels != NULL);
    for (uint32_t y = 0; y < SIDE; ++y) {
        const uint32_t n = y % BAND;
        const uint32_t shift = (n < SLANT) ? n : (n < 2U * SLANT) ? SLANT - 1U : n - SLANT;
        for (uint32_t x = shift % APART; x < SIDE; x += APART) {
            pixels[((size_t)y * SIDE + x) * 3U + y % 2U] = 255U;
        }
    }
    const titellus_picture page = {
        .pixels = pixels, .stride = (size_t)SIDE * 3U, .width = SIDE, .height = SIDE, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    CHECK(count_frames(file, size) == 1U);
    check_file(&page, file, size, 1U);
    titellus_free(file);
    free(pixels);
}

/* The largest pictures have as many groups as readers take. */
static void check_limits(void) {
    static const uint8_t pixel[4];
    uint8_t *file = NULL;
    size_t size = 0;
    titellus_picture p = {.pixels = pixel, .stride = 3, .width = 1, .height = 256U * 58253U, .layout = TITELLUS_RGB};
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_TOO_LARGE);
#if SIZE_MAX <= UINT32_MAX
    p.width = 32768;
    p.height = 32768;
    p.stride = (size_t)32768 * 3U;
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_TOO_LARGE); /* for the addresses that there are */
#endif
    CHECK(file == NULL && size == 0U);
}

typedef struct stopper {
    _Atomic uint32_t left; /* times that it still says to go on */
    _Atomic bool has_stopped;
} stopper;

static bool ask_stopper(void *context) {
    stopper *s = context;
    uint32_t left = atomic_load(&s->left);
    while (left > 0U && !atomic_compare_exchange_weak(&s->left, &left, left - 1U)) {
    }
    if (left == 0U) {
        atomic_store(&s->has_stopped, true);
    }
    return left == 0U;
}

/* There is no memory any more once a caller has cancelled, so this also shows what happens when memory runs out. */
static void check_stops(uint32_t seed, uint32_t step) {
    const titellus_picture page = draw_page(seed, STOPPED_SIDE);
    for (uint32_t steps = 0;; steps += (seed % 2U == 0U) ? step : step + steps / 16U) {
        stopper s = {.left = steps};
        const titellus_options options = {
            .threads = 1U + seed % 4U,
            .cancelled = ask_stopper,
            .cancel_context = &s,
        };
        uint8_t *file = NULL;
        size_t size = 0;
        const titellus_status status = titellus_write(&page, &options, &file, &size);
        if (status == TITELLUS_OK) {
            CHECK(!atomic_load(&s.has_stopped));
            check_file(&page, file, size, 1U);
            titellus_free(file);
            break;
        }
        CHECK(status == TITELLUS_CANCELLED && file == NULL && size == 0U);
    }
    free((void *)(uintptr_t)page.pixels);
}

typedef struct source {
    const titellus_picture *page;
    size_t row_bytes;
    uint32_t next; /* the row that has to be asked for */
    uint32_t end; /* rows from here on cannot be read */
} source;

static bool read_source(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    source *s = context;
    CHECK(first_row == s->next);
    s->next += rows;
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, s->page->pixels + (first_row + y) * s->page->stride, s->row_bytes);
    }
    return s->next <= s->end;
}

typedef struct collected {
    uint8_t *data;
    size_t size;
    bool refuses;
} collected;

static bool collect(void *context, const uint8_t *data, size_t size) {
    collected *c = context;
    if (c->refuses) {
        return false;
    }
    c->data = realloc(c->data, c->size + size);
    CHECK(c->data != NULL);
    memcpy(c->data + c->size, data, size);
    c->size += size;
    return true;
}

static void check_rows(uint32_t seed) {
    const titellus_picture page = draw_page(seed, MOST_SIDE);
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&page, NULL, &file, &size) == TITELLUS_OK);
    source s = {
        .page = &page,
        .row_bytes = (size_t)page.width * ((page.layout == TITELLUS_RGB || page.layout == TITELLUS_BGR) ? 3U : 4U),
        .end = page.height,
    };
    const titellus_rows rows = {
        .read = read_source,
        .context = &s,
        .width = page.width,
        .height = page.height,
        .layout = page.layout,
    };
    collected c = {0};
    const titellus_sink sink = {.write = collect, .context = &c};
    CHECK(titellus_write_rows(&rows, NULL, &sink) == TITELLUS_OK);
    CHECK(c.size == size && memcmp(c.data, file, size) == 0);
    s.next = 0;
    c.refuses = true;
    CHECK(titellus_write_rows(&rows, NULL, &sink) == TITELLUS_SINK_FAILED);
    s.next = 0;
    s.end = page.height - 1U;
    CHECK(titellus_write_rows(&rows, NULL, &sink) == TITELLUS_SOURCE_FAILED);
    free(c.data);
    titellus_free(file);
    free((void *)(uintptr_t)page.pixels);
}

/*
 * The order of the bytes in memory says next to nothing about the file, and bytes without a meaning say nothing. Hashes
 * see the order, and what they hint at may differ a little, unless next to nothing is kept of them.
 */
static void check_layouts(uint32_t seed, bool is_photograph) {
    const titellus_picture page = is_photograph ? draw_photograph(seed, 600U) : draw_page(seed, MOST_SIDE);
    const size_t count = (size_t)page.width * page.height;
    uint8_t *pixels = malloc(count * 4U);
    uint8_t *back = malloc(count * 4U);
    CHECK(pixels != NULL && back != NULL);
    size_t first = 0;
    for (int i = TITELLUS_RGB; i <= (int)TITELLUS_BGR; ++i) {
        const titellus_layout layout = (titellus_layout)i;
        const size_t bytes = (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
        const bool is_bgr = layout == TITELLUS_BGRA || layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
        const bool has_alpha = layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
        for (size_t at = 0; at < count; ++at) {
            uint8_t rgba[4];
            page_pixel(&page, (uint32_t)(at % page.width), (uint32_t)(at / page.width), rgba);
            const uint8_t last = has_alpha ? 255U : (uint8_t)(at * 7U);
            const uint8_t ordered[4] = {rgba[is_bgr ? 2 : 0], rgba[1], rgba[is_bgr ? 0 : 2], last};
            memcpy(pixels + at * bytes, ordered, bytes);
        }
        const size_t stride = page.width * bytes;
        const titellus_picture same = {
            .pixels = pixels, .stride = stride, .width = page.width, .height = page.height, .layout = layout};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&same, NULL, &file, &size) == TITELLUS_OK);
        CHECK(titellus_read(file, size, NULL, layout, back, stride) == TITELLUS_OK);
        for (size_t at = 0; at < count; ++at) {
            CHECK(memcmp(back + at * bytes, pixels + at * bytes, 3U) == 0 &&
                  (bytes == 3U || back[at * 4U + 3U] == 255U));
        }
        first = (i == TITELLUS_RGB) ? size : first;
#ifndef TIT_WEAK_HASHES
        const size_t unlike = (size > first) ? size - first : first - size;
        CHECK(unlike <= first / 100U);
#endif
        titellus_free(file);
    }
    free(back);
    free(pixels);
    free((void *)(uintptr_t)page.pixels);
}

static void check_arguments(void) {
    static const uint8_t pixel[4];
    uint8_t *file = NULL;
    size_t size = 0;
    titellus_picture p = {.pixels = pixel, .stride = 3, .width = 1, .height = 0, .layout = TITELLUS_RGB};
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_BAD_ARGUMENT);
    p.height = 1;
    p.width = 0;
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_BAD_ARGUMENT);
    p.width = 2;
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_BAD_ARGUMENT);
    p.width = UINT32_MAX;
    p.height = UINT32_MAX;
    p.stride = SIZE_MAX;
    CHECK(titellus_write(&p, NULL, &file, &size) == TITELLUS_TOO_LARGE);
    CHECK(file == NULL && size == 0U);
}

/* Any step but 1 leaves out the picture with the most colours. */
int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    for (uint32_t seed = 0; seed < 24U; seed += step) {
        check_layouts(seed, seed % 8U == 7U);
    }
    check_arguments();
    check_pages(1U, PAGES, MOST_SIDE, step);
    check_limits();
    check_equal_hashes();
    check_highest_state();
    check_icon(42U, false, 2750U); /* the padding would put the cost per mark below the threshold */
    check_icon(240U, true, 13000U); /* about 14,900 as a page, 11,400 in one piece */
    check_table();
    check_patterns();
    check_two_ways();
    check_one_piece(WAVES, 6500U);
    check_one_piece(HILLS, 43000U);
    check_tangle();
    check_many_colours(33000U);
    if (step == 1U) {
        check_many_colours(66000U);
    }
    check_pages(1000U, LARGE_PAGES, LARGE_SIDE, step);
    for (uint32_t i = 0; i < STOPPED_PAGES; i += step) {
        check_stops(2000U + i, step);
        check_rows(3000U + i);
    }
    return 0;
}
