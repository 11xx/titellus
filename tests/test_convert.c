#include <pthread.h>
#include <string.h>

#include "../convert/deflate.h"
#include "check.h"
#include "draw_page.h"
#include "make_file.h"
#include "titellus-convert.h"

/* PNG files are taken apart here by the letter of their rules, apart from the code that makes them. */
enum {
    MOST_SIDE = 700,
    PAGES = 60,
    MOST_BITS = 15,
};

typedef struct bytes {
    uint8_t *data;
    size_t size;
    size_t room;
    size_t most; /* the sink fails before it has more; 0 for any number */
    uint32_t calls;
    bool busy;
} bytes;

static bool keep(void *context, const uint8_t *data, size_t size) {
    bytes *b = context;
    CHECK(!b->busy);
    b->busy = true;
    if (b->size + size > b->room) {
        b->room = 2U * (b->size + size);
        b->data = realloc(b->data, b->room);
        CHECK(b->data != NULL);
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
    b->calls += 1U;
    b->busy = false;
    return b->most == 0U || b->size <= b->most;
}

static void drop(bytes *b) {
    free(b->data);
    *b = (bytes){0};
}

/* Inflate, as slow and plain as RFC 1951 tells it. */
typedef struct bit_reader {
    const uint8_t *data;
    size_t size;
    size_t at; /* in bits */
} bit_reader;

static uint32_t bits(bit_reader *in, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i, ++in->at) {
        CHECK(in->at / 8U < in->size);
        value |= ((uint32_t)in->data[in->at / 8U] >> in->at % 8U & 1U) << i;
    }
    return value;
}

typedef struct code {
    uint16_t count[MOST_BITS + 1];
    uint16_t symbol[320];
} code;

static void make_code(code *c, const uint8_t *lengths, uint32_t symbols) {
    *c = (code){0};
    uint32_t first[MOST_BITS + 2] = {0};
    for (uint32_t s = 0; s < symbols; ++s) {
        c->count[lengths[s]] += 1U;
    }
    c->count[0] = 0;
    uint32_t space = 0;
    for (uint32_t n = 1; n <= MOST_BITS; ++n) {
        first[n + 1U] = first[n] + c->count[n];
        space += (uint32_t)c->count[n] << (MOST_BITS - n);
    }
    CHECK(space == 1U << MOST_BITS || first[MOST_BITS + 1] == 1U); /* no code is missing and none is twice */
    for (uint32_t s = 0; s < symbols; ++s) {
        if (lengths[s] != 0U) {
            c->symbol[first[lengths[s]]++] = (uint16_t)s;
        }
    }
}

static uint32_t symbol(bit_reader *in, const code *c) {
    uint32_t value = 0;
    uint32_t first = 0;
    uint32_t index = 0;
    for (uint32_t n = 1; n <= MOST_BITS; ++n) {
        value |= bits(in, 1U);
        if (value - first < c->count[n]) {
            return c->symbol[index + value - first];
        }
        index += c->count[n];
        first = (first + c->count[n]) << 1U;
        value <<= 1U;
    }
    CHECK(false);
    return 0;
}

static void read_codes(bit_reader *in, code *literals, code *distances) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const uint32_t literal_count = bits(in, 5U) + 257U;
    const uint32_t distance_count = bits(in, 5U) + 1U;
    const uint32_t order_count = bits(in, 4U) + 4U;
    CHECK(literal_count <= 286U && distance_count <= 30U);
    uint8_t lengths[320] = {0};
    for (uint32_t i = 0; i < order_count; ++i) {
        lengths[order[i]] = (uint8_t)bits(in, 3U);
    }
    code of_lengths;
    make_code(&of_lengths, lengths, 19U);
    memset(lengths, 0, sizeof lengths);
    for (uint32_t i = 0; i < literal_count + distance_count;) {
        const uint32_t s = symbol(in, &of_lengths);
        uint32_t repeat = 1U;
        uint8_t value = (uint8_t)s;
        if (s == 16U) {
            CHECK(i > 0U);
            value = lengths[i - 1U];
            repeat = 3U + bits(in, 2U);
        } else if (s > 16U) {
            value = 0;
            repeat = (s == 17U) ? 3U + bits(in, 3U) : 11U + bits(in, 7U);
        }
        CHECK(i + repeat <= literal_count + distance_count);
        for (; repeat > 0U; --repeat) {
            lengths[i++] = value;
        }
    }
    CHECK(lengths[256] != 0U);
    make_code(literals, lengths, literal_count);
    make_code(distances, lengths + literal_count, distance_count);
}

static size_t read_block(bit_reader *in, uint8_t *out, size_t at, size_t room) {
    static const uint16_t length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                           31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t length_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                           2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    code literals;
    code distances;
    read_codes(in, &literals, &distances);
    for (uint32_t s; (s = symbol(in, &literals)) != 256U;) {
        if (s < 256U) {
            CHECK(at < room);
            out[at++] = (uint8_t)s;
            continue;
        }
        const uint32_t length = length_base[s - 257U] + bits(in, length_extra[s - 257U]);
        const uint32_t d = symbol(in, &distances);
        const uint32_t extra = (d < 4U) ? 0U : d / 2U - 1U;
        const uint32_t distance = 1U + ((d < 4U) ? d : (2U + d % 2U) << extra) + bits(in, extra);
        CHECK(distance <= at && distance <= 32768U && length <= room - at);
        for (uint32_t i = 0; i < length; ++i, ++at) {
            out[at] = out[at - distance];
        }
    }
    return at;
}

/* The stream has to fill the room to the last byte. */
static void inflate(const uint8_t *data, size_t size, uint8_t *out, size_t room) {
    CHECK(size > 6U && data[0] == 0x78U && (data[0] * 256U + data[1]) % 31U == 0U && (data[1] & 0x20U) == 0U);
    bit_reader in = {.data = data + 2, .size = size - 6U};
    size_t at = 0;
    for (bool is_last = false; !is_last;) {
        is_last = bits(&in, 1U) != 0U;
        const uint32_t type = bits(&in, 2U);
        if (type == 0U) {
            in.at = (in.at + 7U) & ~(size_t)7U;
            const uint32_t length = bits(&in, 16U);
            CHECK(bits(&in, 16U) == (length ^ 0xFFFFU));
            CHECK(length <= room - at && length <= in.size - in.at / 8U);
            memcpy(out + at, in.data + in.at / 8U, length);
            at += length;
            in.at += (size_t)length * 8U;
        } else {
            CHECK(type == 2U); /* the encoder has no use for fixed codes */
            at = read_block(&in, out, at, room);
        }
    }
    CHECK(at == room && (in.at + 7U) / 8U == in.size);
    uint32_t low = 1U;
    uint32_t high = 0;
    for (size_t i = 0; i < room; ++i) {
        low = (low + out[i]) % 65521U;
        high = (high + low) % 65521U;
    }
    const uint8_t *sum = data + size - 4U;
    CHECK(sum[0] == high >> 8U && sum[1] == (high & 255U) && sum[2] == low >> 8U && sum[3] == (low & 255U));
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24U | (uint32_t)p[1] << 16U | (uint32_t)p[2] << 8U | p[3];
}

static uint32_t crc(const uint8_t *data, size_t size) {
    static uint32_t table[256];
    if (table[1] == 0U) {
        for (uint32_t i = 0; i < 256U; ++i) {
            table[i] = i;
            for (int bit = 0; bit < 8; ++bit) {
                table[i] = table[i] >> 1U ^ ((table[i] & 1U) != 0U ? 0xEDB88320U : 0U);
            }
        }
    }
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < size; ++i) {
        c = c >> 8U ^ table[(c ^ data[i]) & 255U];
    }
    return ~c;
}

static uint8_t paeth(int left, int up, int corner) {
    const int to_left = abs(up - corner);
    const int to_up = abs(left - corner);
    const int to_corner = abs(left + up - 2 * corner);
    return (uint8_t)((to_left <= to_up && to_left <= to_corner) ? left : (to_up <= to_corner) ? up : corner);
}

/* The rows of a PNG without gaps, which free releases. */
static uint8_t *read_png(const bytes *png, uint32_t width, uint32_t height, uint32_t channels) {
    static const uint8_t signature[8] = {0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n'};
    CHECK(png->size > 57U && memcmp(png->data, signature, sizeof signature) == 0);
    uint8_t *joined = malloc(png->size);
    CHECK(joined != NULL);
    size_t size = 0;
    size_t at = sizeof signature;
    for (uint32_t index = 0; at < png->size; ++index) {
        CHECK(png->size - at >= 12U && be32(png->data + at) <= png->size - at - 12U);
        const uint32_t length = be32(png->data + at);
        const uint8_t *type = png->data + at + 4U;
        const uint8_t *body = type + 4U;
        CHECK(be32(body + length) == crc(type, length + 4U));
        at += length + 12U;
        if (index == 0U) {
            const uint8_t rest[5] = {8U, (channels == 4U) ? 6U : 2U, 0U, 0U, 0U};
            CHECK(memcmp(type, "IHDR", 4U) == 0 && length == 13U && be32(body) == width && be32(body + 4) == height);
            CHECK(memcmp(body + 8, rest, sizeof rest) == 0);
        } else if (at == png->size) {
            CHECK(memcmp(type, "IEND", 4U) == 0 && length == 0U);
        } else {
            CHECK(memcmp(type, "IDAT", 4U) == 0);
            memcpy(joined + size, body, length);
            size += length;
        }
    }
    const size_t row = (size_t)width * channels;
    uint8_t *lines = malloc((row + 1U) * height);
    uint8_t *pixels = malloc(row * height);
    CHECK(lines != NULL && pixels != NULL);
    inflate(joined, size, lines, (row + 1U) * height);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *line = lines + (row + 1U) * y;
        uint8_t *to = pixels + row * y;
        CHECK(line[0] <= 4U);
        for (size_t i = 0; i < row; ++i) {
            const uint8_t left = (i >= channels) ? *(to + i - channels) : 0U;
            const uint8_t up = (y > 0U) ? *(to + i - row) : 0U;
            const uint8_t corner = (y > 0U && i >= channels) ? *(to + i - row - channels) : 0U;
            const int guess = (line[0] == 0U)   ? 0
                              : (line[0] == 1U) ? left
                              : (line[0] == 2U) ? up
                              : (line[0] == 3U) ? (left + up) / 2
                                                : paeth(left, up, corner);
            to[i] = (uint8_t)(line[i + 1U] + guess);
        }
    }
    free(lines);
    free(joined);
    return pixels;
}

static bool has_alpha(titellus_layout layout) {
    return layout == TITELLUS_RGBA || layout == TITELLUS_BGRA;
}

static void check_png(const bytes *png, const titellus_picture *picture) {
    const uint32_t channels = has_alpha(picture->layout) ? 4U : 3U;
    uint8_t *pixels = read_png(png, picture->width, picture->height, channels);
    const bool same_order = picture->layout == TITELLUS_RGB || picture->layout == TITELLUS_RGBA;
    const size_t row = (size_t)picture->width * channels;
    for (uint32_t y = 0; y < picture->height; ++y) {
        if (same_order) {
            CHECK(memcmp(pixels + y * row, picture->pixels + y * picture->stride, row) == 0);
            continue;
        }
        for (uint32_t x = 0; x < picture->width; ++x) {
            uint8_t rgba[4];
            page_pixel(picture, x, y, rgba);
            CHECK(memcmp(pixels + y * row + (size_t)x * channels, rgba, channels) == 0);
        }
    }
    free(pixels);
}

/* Gives a picture's rows and stops where a test wants it to. */
typedef struct source {
    const titellus_picture *picture;
    uint32_t next_row;
    uint32_t fails_at; /* and later rows; 0 for never */
    uint32_t cancels_at;
} source;

static size_t bytes_of(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

static bool give_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    source *s = context;
    CHECK(first_row == s->next_row && rows > 0U && rows <= s->picture->height - first_row);
    s->next_row += rows;
    const size_t row = (size_t)s->picture->width * bytes_of(s->picture->layout);
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, s->picture->pixels + (first_row + y) * s->picture->stride, row);
    }
    return s->fails_at == 0U || s->next_row < s->fails_at;
}

static bool is_cancelled(void *context) {
    const source *s = context;
    return s->cancels_at != 0U && s->next_row >= s->cancels_at;
}

static titellus_status write_png(source *s, uint32_t threads, bytes *png) {
    const titellus_rows rows = {
        .read = give_rows,
        .context = s,
        .width = s->picture->width,
        .height = s->picture->height,
        .layout = s->picture->layout,
    };
    const titellus_options options = {.threads = threads, .cancelled = is_cancelled, .cancel_context = s};
    const titellus_sink sink = {.write = keep, .context = png};
    return titellus_write_png(&rows, &options, &sink);
}

/* The bytes do not depend on the number of threads. */
static size_t check_picture(const titellus_picture *picture) {
    bytes first = {0};
    for (uint32_t threads = 1; threads <= 5U; threads += 4U) {
        bytes png = {0};
        source s = {.picture = picture};
        CHECK(write_png(&s, threads, &png) == TITELLUS_OK && s.next_row == picture->height);
        if (threads == 1U) {
            check_png(&png, picture);
            first = png;
        } else {
            CHECK(png.size == first.size && memcmp(png.data, first.data, png.size) == 0);
            drop(&png);
        }
    }
    const size_t size = first.size;
    drop(&first);
    return size;
}

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 15U) * 0x2C1B3C6DU;
    v = (v ^ v >> 12U) * 0x297A2D39U;
    return v ^ v >> 15U;
}

enum {
    FLAT,
    GRADIENT,
    TILES, /* a small picture repeated down and across */
    GRAIN, /* a gradient with a little noise */
    NOISE,
    RUNS, /* equal pixels in runs of every length around the longest match */
    SPARSE, /* two values, one of them rare */
    STACKED, /* a different one of these every few rows */
    PATTERNS,
};

static uint8_t pattern(int kind, uint32_t x, uint32_t y, uint32_t c) {
    switch (kind) {
    case FLAT:
        return (uint8_t)(200U + c);
    case GRADIENT:
        return (uint8_t)(x / 3U + y / 2U + c * 40U);
    case TILES:
        return (uint8_t)mix(x % 37U + y % 7U * 64U + c * 1024U);
    case GRAIN:
        return (uint8_t)(x / 5U + y / 7U + mix(x + y * 4099U + c * 65537U) % 5U);
    case NOISE:
        return (uint8_t)mix(x * 31337U + y * 7919U + c);
    case RUNS:
        return (uint8_t)mix(x / (80U + y % 12U) + y / 5U * 77U);
    case SPARSE:
        return (mix(x + y * 8191U) % 97U == 0U) ? 255U : 0U;
    default:
        return pattern((int)(y / 3U % STACKED), x, y, c);
    }
}

static titellus_picture draw(int kind, uint32_t width, uint32_t height, titellus_layout layout) {
    const size_t size = bytes_of(layout);
    uint8_t *pixels = malloc((size_t)width * height * size);
    CHECK(pixels != NULL);
    for (size_t i = 0; i < (size_t)width * height * size; ++i) {
        const uint32_t pixel = (uint32_t)(i / size);
        pixels[i] = pattern(kind, pixel % width, pixel / width, (uint32_t)(i % size));
    }
    return (titellus_picture){
        .pixels = pixels, .stride = (size_t)width * size, .width = width, .height = height, .layout = layout};
}

static void release(const titellus_picture *picture) {
    free((void *)(uintptr_t)picture->pixels);
}

static void test_shapes(uint32_t step) {
    static const uint32_t shapes[][2] = {{1, 1},   {1, 700},   {2, 3},      {5, 9},
                                         {700, 1}, {333, 211}, {12000, 30}, {500, 1100}};
    for (uint32_t i = 0; i < sizeof shapes / sizeof *shapes * PATTERNS; i += step) {
        const uint32_t *shape = shapes[i / PATTERNS];
        const uint32_t kind = i % PATTERNS;
        const titellus_layout layout = (titellus_layout)((i / PATTERNS + kind) % (TITELLUS_BGR + 1U));
        const titellus_picture picture = draw((int)kind, shape[0], shape[1], layout);
        (void)check_picture(&picture);
        release(&picture);
    }
}

/* Rows stay unfiltered where pixels repeat and are filtered where they drift, and both show in the size. */
static void test_sizes(void) {
    const uint32_t raw = 1000U * 800U * 3U;
    const uint32_t most[] = {[FLAT] = raw / 200U,
                             [GRADIENT] = raw / 50U,
                             [TILES] = raw / 50U,
                             [GRAIN] = raw / 100U * 45U,
                             [NOISE] = raw + raw / 1000U};
    for (int kind = 0; kind <= NOISE; ++kind) {
        const titellus_picture picture = draw(kind, 1000U, 800U, TITELLUS_RGB);
        CHECK(check_picture(&picture) < most[kind]);
        release(&picture);
    }
}

/* Byte counts that grow like Fibonacci numbers ask for codes longer than an encoder may write. */
static void test_skewed_bytes(void) {
    enum { WIDTH = 400, HEIGHT = 300, SIZE = WIDTH * HEIGHT * 4 };
    static uint8_t pixels[SIZE];
    size_t at = 0;
    for (uint32_t value = 0, count = 1, following = 1; at < SIZE; ++value) {
        for (uint32_t i = 0; i < count && at < SIZE; ++i) {
            pixels[at++] = (uint8_t)(value * 57U);
        }
        const uint32_t sum = count + following;
        count = following;
        following = sum;
    }
    for (uint32_t i = SIZE; i > 1U; --i) {
        const uint32_t j = mix(i) % i;
        const uint8_t swap = pixels[i - 1U];
        pixels[i - 1U] = pixels[j];
        pixels[j] = swap;
    }
    const titellus_picture picture = {
        .pixels = pixels, .stride = WIDTH * 4, .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGBA};
    (void)check_picture(&picture);
}

/*
 * An encoder counts the bytes it was given after a table of 2^15 words, and clears the table before the count could
 * wrap. Pieces do not depend on earlier ones, so each must come out as a fresh encoder writes it.
 */
static void test_counter_near_its_end(void) {
    enum { LENGTH = 60000, COUNTER = 1 << 15 };
    static uint8_t data[LENGTH];
    uint8_t *fresh = malloc(tit_deflate_bound(LENGTH));
    uint8_t *again = malloc(tit_deflate_bound(LENGTH));
    uint8_t *memory = malloc(tit_deflate_size());
    CHECK(fresh != NULL && again != NULL && memory != NULL);
    for (uint32_t i = 0; i < LENGTH; ++i) {
        data[i] = (uint8_t)mix(i % 5000U / 3U);
    }
    tit_deflate *d = tit_deflate_init(memory);
    const size_t size = tit_deflate_encode(d, data, LENGTH, 3U, 300U, false, fresh);
    uint8_t *counter = memory + COUNTER * sizeof(uint32_t);
    uint32_t count = 0U;
    memcpy(&count, counter, sizeof count);
    CHECK(size < LENGTH && count == LENGTH);
    count = UINT32_MAX - 2U * TIT_DEFLATE_MAX_INPUT - LENGTH;
    memcpy(counter, &count, sizeof count);
    for (int piece = 0; piece < 4; ++piece) {
        CHECK(tit_deflate_encode(d, data, LENGTH, 3U, 300U, false, again) == size);
        CHECK(memcmp(again, fresh, size) == 0);
    }
    memcpy(&count, counter, sizeof count);
    CHECK(count <= 3U * LENGTH);
    free(memory);
    free(again);
    free(fresh);
}

/* The highest bytes fill the sums of the vector code the most. */
static void test_checksum(void) {
    enum { LENGTH = 20000 };
    static uint8_t data[LENGTH];
    for (uint32_t i = 0; i < LENGTH; ++i) {
        data[i] = (i < LENGTH / 2) ? 255U : (uint8_t)mix(i);
    }
    static const size_t lengths[] = {0U, 1U, 15U, 255U, 256U, 257U, 5376U, 5552U, 5633U, LENGTH};
    for (size_t k = 0; k < sizeof lengths / sizeof *lengths; ++k) {
        uint32_t low = 1U;
        uint32_t high = 0U;
        for (size_t i = 0; i < lengths[k]; ++i) {
            low = (low + data[i]) % 65521U;
            high = (high + low) % 65521U;
        }
        const uint32_t whole = high << 16U | low;
        const size_t part = lengths[k] / 3U;
        const uint32_t second = tit_adler32(1U, data + part, lengths[k] - part);
        CHECK(tit_adler32(1U, data, lengths[k]) == whole);
        CHECK(tit_adler32_join(tit_adler32(1U, data, part), second, lengths[k] - part) == whole);
    }
}

static void test_failures(void) {
    const titellus_picture picture = draw(NOISE, 1200U, 1500U, TITELLUS_RGBX);
    const struct {
        uint32_t fails_at, cancels_at;
        size_t most;
        titellus_status status;
    } cases[] = {
        {.fails_at = 1U, .status = TITELLUS_SOURCE_FAILED}, {.fails_at = 700U, .status = TITELLUS_SOURCE_FAILED},
        {.cancels_at = 700U, .status = TITELLUS_CANCELLED}, {.most = 20U, .status = TITELLUS_SINK_FAILED},
        {.most = 1500000U, .status = TITELLUS_SINK_FAILED},
    };
    for (uint32_t i = 0; i < 5U * sizeof cases / sizeof *cases; ++i) {
        const uint32_t c = i / 5U;
        bytes png = {.most = cases[c].most};
        source s = {.picture = &picture, .fails_at = cases[c].fails_at, .cancels_at = cases[c].cancels_at};
        CHECK(write_png(&s, i % 5U, &png) == cases[c].status);
        CHECK(s.next_row < picture.height);
        const uint32_t calls = png.calls;
        CHECK(png.data == NULL || calls > 0U);
        drop(&png);
    }
    source s = {.picture = &picture};
    bytes png = {0};
    const titellus_sink sink = {.write = keep, .context = &png};
    titellus_rows rows = {.read = give_rows, .context = &s, .width = 0U, .height = 5U};
    CHECK(titellus_write_png(&rows, NULL, &sink) == TITELLUS_BAD_ARGUMENT);
    rows.width = 1000001U;
    CHECK(titellus_write_png(&rows, NULL, &sink) == TITELLUS_TOO_LARGE);
    const titellus_colour display_p3 = {.primaries = 12U, .transfer = 13U};
    rows = (titellus_rows){.read = give_rows, .context = &s, .width = 5U, .height = 5U, .colour = &display_p3};
    CHECK(titellus_write_png(&rows, NULL, &sink) == TITELLUS_UNSUPPORTED);
    rows = (titellus_rows){.read = give_rows, .context = &s, .width = 5U, .height = 5U, .layout = TITELLUS_RGB16};
    CHECK(titellus_write_png(&rows, NULL, &sink) == TITELLUS_BAD_ARGUMENT);
    CHECK(png.calls == 0U && s.next_row == 0U);
    release(&picture);
}

static titellus_status convert(const uint8_t *file, size_t size, const char *type, bytes *out) {
    const titellus_sink sink = {.write = keep, .context = out};
    return titellus_convert(file, size, type, NULL, &sink);
}

static void check_convert(const titellus_picture *picture) {
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(picture, NULL, &file, &size) == TITELLUS_OK);
    bytes png = {0};
    CHECK(convert(file, size, "image/png", &png) == TITELLUS_OK);
    titellus_info info;
    CHECK(titellus_read_info(file, size, &info) == TITELLUS_OK);
    titellus_picture seen = *picture; /* without the alpha that a file leaves out because it says nothing */
    if (!info.has_alpha) {
        seen.layout = (seen.layout == TITELLUS_RGBA)   ? TITELLUS_RGBX
                      : (seen.layout == TITELLUS_BGRA) ? TITELLUS_BGRX
                                                       : seen.layout;
    }
    check_png(&png, &seen);
    drop(&png);
    CHECK(convert(file, size, "image/jxl", &png) == TITELLUS_OK);
    CHECK(png.size == size && memcmp(png.data, file, size) == 0);
    drop(&png);
    const titellus_status cut = convert(file, size - 1U, "image/png", &png);
    CHECK(cut == TITELLUS_CUT_OFF || cut == TITELLUS_DAMAGED);
    drop(&png);
    titellus_free(file);
}

static void test_convert(uint32_t step) {
    CHECK(strcmp(titellus_convert_types[0], "image/jxl") == 0 && strcmp(titellus_convert_types[1], "image/png") == 0);
    CHECK(titellus_convert_types[2] == NULL);
    for (uint32_t seed = 0; seed < PAGES; seed += step) {
        const titellus_picture page = draw_page(seed, MOST_SIDE);
        (void)check_picture(&page);
        check_convert(&page);
        release(&page);
    }
    /* Longer than what is in memory at once. */
    const titellus_picture tall = draw(FLAT, 260U, 66000U, TITELLUS_RGB);
    check_convert(&tall);
    release(&tall);
    static const uint8_t other[] = "\x89PNG\r\n\x1a\n and more than that";
    bytes out = {0};
    CHECK(convert(other, sizeof other, "image/png", &out) == TITELLUS_NOT_JXL);
    CHECK(convert(other, sizeof other, "image/webp", &out) == TITELLUS_BAD_ARGUMENT);
    CHECK(out.calls == 0U);
}

/* What an ordinary PNG would lose. */
static void test_refused(void) {
    static const uint8_t pixels[8 * 8 * 8] = {1, 2, 3};
    static const titellus_colour linear = {.primaries = 1U, .transfer = 8U};
    for (uint32_t i = 0; i < 3U; ++i) {
        const titellus_picture picture = {
            .pixels = pixels,
            .stride = 64U,
            .width = 8U,
            .height = 8U,
            .layout = (i == 0U) ? TITELLUS_RGBA16 : TITELLUS_RGBA,
            .is_multiplied = i == 1U,
            .colour = (i == 2U) ? &linear : NULL,
        };
        uint8_t *file = NULL;
        size_t size = 0;
        bytes out = {0};
        CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
        CHECK(convert(file, size, "image/png", &out) == TITELLUS_UNSUPPORTED && out.calls == 0U);
        titellus_free(file);
    }
}

static void test_other_colours(uint32_t step) {
    uint32_t refused = 0;
    for (uint64_t seed = 1; seed <= 50U; seed += step) {
        made_file made;
        made_file_open(seed, 0U, &made);
        titellus_info info;
        CHECK(titellus_read_info(made.data, made.size, &info) == TITELLUS_OK);
        bytes out = {0};
        const titellus_status status = convert(made.data, made.size, "image/png", &out);
        if (info.has_other_colours) {
            CHECK(status == TITELLUS_UNSUPPORTED && out.calls == 0U);
            refused += 1U;
        } else if (status == TITELLUS_OK && made.is_exact) {
            const titellus_picture picture = {
                .pixels = made.rgba,
                .stride = (size_t)made.width * 4U,
                .width = made.width,
                .height = made.height,
                .layout = info.has_alpha ? TITELLUS_RGBA : TITELLUS_RGBX,
            };
            check_png(&out, &picture);
        }
        drop(&out);
        made_file_close(&made);
    }
    CHECK(refused > 0U || step > 1U);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    test_shapes(step);
    test_sizes();
    test_skewed_bytes();
    test_counter_near_its_end();
    test_checksum();
    test_failures();
    test_convert(step);
    test_refused();
    test_other_colours(step);
    return 0;
}
