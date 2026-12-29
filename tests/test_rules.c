#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "entropy.h"
#include "memory.h"
#include "titellus.h"

#include "check.h"
#include "odd_files.h"
#include "tiny_files.h"

/* Files that break one rule each, beside sound ones that look much the same. */

enum {
    WIDTH = 21,
    HEIGHT = 14,
    HEADER_BYTES = 8, /* of fast_file, whose frame stands behind them */
    LAST = INT32_MIN, /* added to the number of the last part */
    ANY = 0, /* sizes of boxes that are what they should be */
    OPEN,
    CUT,
};

static void put_bytes(tit_bits *w, const uint8_t *data, size_t size) {
    CHECK(tit_bits_reserve(w, size + TIT_BITS_SLACK));
    for (size_t i = 0; i < size; ++i) {
        tit_put(w, data[i], 8U);
    }
}

static void put_big(tit_bits *w, uint32_t v) {
    const uint8_t bytes[4] = {(uint8_t)(v >> 24U), (uint8_t)(v >> 16U), (uint8_t)(v >> 8U), (uint8_t)v};
    put_bytes(w, bytes, sizeof bytes);
}

static titellus_status read_whole(const uint8_t *data, size_t size) {
    static uint8_t pixels[1 << 20];
    titellus_info info;
    titellus_status status = titellus_read_info(data, size, &info);
    if (status == TITELLUS_OK) {
        const size_t stride = (size_t)info.width * 4U;
        CHECK(stride * info.height <= sizeof pixels);
        status = titellus_read(data, size, NULL, TITELLUS_RGBA, pixels, stride);
        CHECK(status != TITELLUS_OK || info.can_read);
    }
    return status;
}

/* Reads the file and lets go of it. */
static titellus_status read_and_drop(tit_bits *w) {
    tit_align(w);
    uint8_t *exact = malloc(w->len); /* so that a sanitizer sees where it ends */
    CHECK(exact != NULL);
    memcpy(exact, w->data, w->len);
    const titellus_status status = read_whole(exact, w->len);
    free(exact);
    tit_drop(w->data);
    return status;
}

static void check_status(tit_bits *w, titellus_status want) {
    CHECK(read_and_drop(w) == want);
}

/* A container. Its parts are given as letters: see put_letter. */
static void put_signature(tit_bits *w) {
    static const uint8_t signature[12] = {0U, 0U, 0U, 12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U};
    put_bytes(w, signature, sizeof signature);
}

static void put_box(tit_bits *w, const char *type, const uint8_t *data, size_t size, uint32_t kind) {
    put_big(w, (kind == OPEN) ? 0U : (uint32_t)size + 8U + ((kind == CUT) ? 1U : 0U));
    put_bytes(w, (const uint8_t *)type, 4U);
    put_bytes(w, data, size);
}

static void put_part(tit_bits *w, uint32_t index, size_t from, size_t to) {
    put_big(w, (uint32_t)(to - from) + 12U);
    put_bytes(w, (const uint8_t *)"jxlp", 4U);
    put_big(w, index);
    put_bytes(w, fast_file + from, to - from);
}

/* t type, n newer type, b m s wrong types, w whole, c cut, o with open size, x other, y cut, 0 to 2 parts, L last. */
static void put_letter(tit_bits *w, char letter) {
    static const uint8_t brand[12] = {'j', 'x', 'l', ' ', 0U, 0U, 0U, 0U, 'j', 'x', 'l', ' '};
    static const size_t ends[4] = {0U, 7U, 7U, 66U};
    switch (letter) {
    case 't':
        put_box(w, "ftyp", brand, sizeof brand, ANY);
        break;
    case 'b':
        put_box(w, "ftyp", (const uint8_t *)"png \0\0\0\0jxl ", 12U, ANY);
        break;
    case 'n':
        put_box(w, "ftyp", (const uint8_t *)"jxl \0\0\0\1jxl jxm ", 16U, ANY);
        break;
    case 'm':
        put_box(w, "ftyp", (const uint8_t *)"jxl \0\0\0\2jxl ", 12U, ANY);
        break;
    case 's':
        put_box(w, "ftyp", brand, 8U, ANY);
        break;
    case 'w':
        put_box(w, "jxlc", fast_file, sizeof fast_file, ANY);
        break;
    case 'c':
        put_box(w, "jxlc", fast_file, sizeof fast_file, CUT);
        break;
    case 'o':
        put_box(w, "jxlc", fast_file, sizeof fast_file, OPEN);
        break;
    case 'x':
        put_box(w, "abcd", brand, sizeof brand, ANY);
        break;
    case 'y':
        put_box(w, "abcd", brand, sizeof brand, CUT);
        break;
    case 'L':
        put_part(w, 3U | (uint32_t)LAST, ends[3], sizeof fast_file);
        break;
    default:
        put_part(w, (uint32_t)(letter - '0'), ends[letter - '0'], ends[letter - '0' + 1]);
        break;
    }
}

static void check_container(const char *letters, titellus_status want) {
    tit_bits w = {0};
    put_signature(&w);
    for (const char *c = letters; *c != '\0'; ++c) {
        put_letter(&w, *c);
    }
    check_status(&w, want);
}

static void check_containers(void) {
    static const char *const sound[] = {"tw",        "nw",    "to",    "txw",     "txwx", "t012L",
                                        "t0x1x2xLx", "n012L", "n102L", "nxL2x10", "n0L21"};
    static const char *const damaged[] = {"w",      "bw",     "mw",     "sw",     "xtw",    "ttw",   "tww",
                                          "t0w",    "tw0",    "t102L",  "t02L",   "t012LL", "tL012", "n0012L",
                                          "nL0012", "n012LL", "nLL012", "n21L20", "nw0",    "n1w"};
    static const char *const cut[] = {"", "t", "tx", "tc", "twy", "t012", "t0", "n1", "n10", "nL12", "n01L"};
    for (size_t i = 0; i < sizeof sound / sizeof *sound; ++i) {
        check_container(sound[i], TITELLUS_OK);
    }
    for (size_t i = 0; i < sizeof damaged / sizeof *damaged; ++i) {
        check_container(damaged[i], TITELLUS_DAMAGED);
    }
    for (size_t i = 0; i < sizeof cut / sizeof *cut; ++i) {
        check_container(cut[i], TITELLUS_CUT_OFF);
    }
}

/*
 * Every way to line up to four parts with numbers from 0 to 4 of which any may be marked as the last. The part 0 holds
 * the whole picture, so that only the numbers tell what is missing. All have to be there once, the highest marked.
 */
static void check_part_numbers(void) {
    enum { NUMBERS = 5, KINDS = 2 * NUMBERS, MOST = 4 };
    uint32_t ways = 1;
    for (uint32_t count = 1; count <= MOST; ++count) {
        ways *= KINDS;
        for (uint32_t way = 0; way < ways; ++way) {
            tit_bits w = {0};
            uint32_t seen = 0;
            uint32_t marks = 0;
            put_signature(&w);
            put_letter(&w, 'n');
            for (uint32_t i = 0, rest = way; i < count; ++i, rest /= KINDS) {
                const uint32_t number = rest % NUMBERS;
                const bool is_last = rest % KINDS >= NUMBERS;
                put_part(&w, number | (is_last ? (uint32_t)LAST : 0U), 0U, (number == 0U) ? sizeof fast_file : 0U);
                seen |= UINT32_C(1) << number;
                marks += is_last ? 1U + (number + 1U != count) : 0U;
            }
            const bool is_whole = seen == (UINT32_C(1) << count) - 1U && marks == 1U;
            CHECK((read_and_drop(&w) == TITELLUS_OK) == is_whole);
        }
    }
}

/* Boxes with sizes below that of their own header, and with sizes of 64 bits. */
static void check_box_sizes(void) {
    static const struct {
        uint32_t size;
        uint32_t more; /* the size behind the type, when size is 1 */
        titellus_status want;
    } cases[] = {
        {7U, 0U, TITELLUS_DAMAGED},
        {1U, 0U, TITELLUS_DAMAGED},
        {1U, 15U, TITELLUS_DAMAGED},
        {1U, (uint32_t)sizeof fast_file + 16U, TITELLUS_OK},
        {1U, (uint32_t)sizeof fast_file + 17U, TITELLUS_CUT_OFF},
        {1U, UINT32_MAX, TITELLUS_CUT_OFF},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        tit_bits w = {0};
        put_signature(&w);
        put_letter(&w, 't');
        put_big(&w, cases[i].size);
        put_bytes(&w, (const uint8_t *)"jxlc", 4U);
        if (cases[i].size == 1U) {
            put_big(&w, 0U);
            put_big(&w, cases[i].more);
        }
        put_bytes(&w, fast_file, sizeof fast_file);
        check_status(&w, cases[i].want);
    }
}

/* Many parts of a byte need no more memory than a few. */
static void check_many_parts(void) {
    tit_bits w = {0};
    put_signature(&w);
    put_letter(&w, 't');
    for (uint32_t i = 0; i < sizeof fast_file; ++i) {
        put_part(&w, i | ((i + 1U == sizeof fast_file) ? (uint32_t)LAST : 0U), i, i + 1U);
    }
    check_status(&w, TITELLUS_OK);
}

/* What a header says, where it is not the usual. */
typedef struct header {
    uint32_t signature;
    uint32_t side; /* for both, or 0 for the size of fast_file */
    uint32_t depth_bits; /* how many of depth; 0 for 8 bits */
    uint32_t depth;
    bool names_colours;
    uint32_t space;
    uint32_t white;
    uint32_t primaries;
    uint32_t gamma; /* or 0 for a curve by number */
    bool has_gamma;
    uint32_t curve;
    uint32_t intent;
    bool has_brightness;
    uint32_t most;
    uint32_t least;
    bool is_share;
    uint32_t linear_below;
} header;

static const header usual = {
    .signature = 0x0AFFU,
    .white = 1U,
    .primaries = 1U,
    .curve = 13U,
    .most = 0x5BF8U, /* 255 */
};

static void put_choice(tit_bits *w, uint32_t v) {
    if (v < 2U) {
        tit_put(w, v, 2U);
    } else if (v < 18U) {
        tit_put(w, 2U | (v - 2U) << 2U, 6U);
    } else {
        tit_put(w, 3U | (v - 18U) << 2U, 8U);
    }
}

static void put_side(tit_bits *w, uint32_t v) {
    tit_put(w, 3U, 2U);
    tit_put(w, v - 1U, 30U);
}

static void put_header(tit_bits *w, const header *h) {
    CHECK(tit_bits_reserve(w, 64U + TIT_BITS_SLACK));
    tit_put(w, h->signature, 16U);
    tit_put(w, 0U, 1U); /* the size is not in blocks */
    put_side(w, (h->side != 0U) ? h->side : HEIGHT);
    tit_put(w, 0U, 3U);
    put_side(w, (h->side != 0U) ? h->side : WIDTH);
    tit_put(w, 0U, 1U); /* not all is the usual */
    tit_put(w, h->has_brightness ? 1U : 0U, 1U);
    if (h->has_brightness) {
        tit_put(w, 0U, 6U); /* no other of these fields */
    }
    tit_put(w, h->depth, (h->depth_bits != 0U) ? h->depth_bits : 3U);
    tit_put(w, 1U, 1U); /* 16 bits do for samples */
    tit_put(w, 0U, 2U); /* no alpha */
    tit_put(w, 0U, 1U); /* colours as they are */
    tit_put(w, h->names_colours ? 0U : 1U, 1U);
    if (h->names_colours) {
        tit_put(w, 0U, 1U); /* no profile */
        put_choice(w, h->space);
        put_choice(w, h->white);
        put_choice(w, h->primaries);
        tit_put(w, h->has_gamma ? 1U : 0U, 1U);
        if (h->has_gamma) {
            tit_put(w, h->gamma, 24U);
        } else {
            put_choice(w, h->curve);
        }
        put_choice(w, h->intent);
    }
    if (h->has_brightness) {
        tit_put(w, 0U, 1U);
        tit_put(w, h->most, 16U);
        tit_put(w, h->least, 16U);
        tit_put(w, h->is_share ? 1U : 0U, 1U);
        tit_put(w, h->linear_below, 16U);
    }
    tit_put(w, 0U, 2U); /* nothing that this format does not know yet */
    tit_put(w, 1U, 1U); /* the usual ways of changing size */
    tit_align(w);
}

static void check_header(header h, titellus_status want) {
    tit_bits w = {0};
    put_header(&w, &h);
    put_bytes(&w, fast_file + HEADER_BYTES, sizeof fast_file - HEADER_BYTES);
    check_status(&w, want);
}

static void check_colours(void) {
    header h = usual;
    check_header(h, TITELLUS_OK);
    h.names_colours = true;
    check_header(h, TITELLUS_OK);
    static const struct {
        size_t field;
        uint32_t value;
        titellus_status want;
    } cases[] = {
        {offsetof(header, space), 3U, TITELLUS_OK},        {offsetof(header, space), 4U, TITELLUS_DAMAGED},
        {offsetof(header, white), 11U, TITELLUS_OK},       {offsetof(header, white), 0U, TITELLUS_DAMAGED},
        {offsetof(header, primaries), 11U, TITELLUS_OK},   {offsetof(header, primaries), 10U, TITELLUS_DAMAGED},
        {offsetof(header, curve), 18U, TITELLUS_OK},       {offsetof(header, curve), 0U, TITELLUS_DAMAGED},
        {offsetof(header, intent), 3U, TITELLUS_OK},       {offsetof(header, intent), 4U, TITELLUS_DAMAGED},
        {offsetof(header, intent), 64U, TITELLUS_DAMAGED}, {offsetof(header, signature), 0x4141U, TITELLUS_NOT_JXL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        header changed = h;
        memcpy((uint8_t *)&changed + cases[i].field, &cases[i].value, sizeof cases[i].value);
        check_header(changed, cases[i].want);
    }
    h.has_gamma = true;
    check_header(h, TITELLUS_DAMAGED);
    h.gamma = 10000000U;
    check_header(h, TITELLUS_OK);
    h.gamma += 1U;
    check_header(h, TITELLUS_DAMAGED);
}

static void check_brightness(void) {
    static const struct {
        uint32_t most;
        uint32_t least;
        uint32_t linear_below;
        bool is_share;
        titellus_status want;
    } cases[] = {
        {0x5BF8U, 0U, 0U, false, TITELLUS_OK},           {0x5BF8U, 0x5BF8U, 0x5BF8U, false, TITELLUS_OK},
        {0x5BF8U, 0U, 0x3C00U, true, TITELLUS_OK},       {0x5BF8U, 0U, 0x3C01U, true, TITELLUS_DAMAGED},
        {0x5BF8U, 0x8000U, 0x8000U, false, TITELLUS_OK}, {0U, 0U, 0U, false, TITELLUS_DAMAGED},
        {0x7E00U, 0U, 0U, false, TITELLUS_DAMAGED},      {0x7C00U, 0U, 0U, false, TITELLUS_DAMAGED},
        {0xBC00U, 0U, 0U, false, TITELLUS_DAMAGED},      {0x5BF8U, 0x5BF9U, 0U, false, TITELLUS_DAMAGED},
        {0x5BF8U, 0U, 0x7C00U, false, TITELLUS_DAMAGED},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        header h = usual;
        h.has_brightness = true;
        h.most = cases[i].most;
        h.least = cases[i].least;
        h.linear_below = cases[i].linear_below;
        h.is_share = cases[i].is_share;
        check_header(h, cases[i].want);
    }
}

/* Depths as they stand in a header, with the bit that chooses between whole numbers and fractions first. */
static void check_depths(void) {
    header h = usual;
    h.depth_bits = 9U;
    h.depth = 7U << 3U | 6U; /* 8 again, the long way */
    check_header(h, TITELLUS_OK);
    h.depth = 9U << 3U | 6U;
    check_header(h, TITELLUS_UNSUPPORTED);
    h.depth = 31U << 3U | 6U;
    check_header(h, TITELLUS_DAMAGED);
    h.depth_bits = 7U;
    h.depth = 7U << 3U | 1U; /* a fraction in 32 bits, 8 of them for its exponent */
    check_header(h, TITELLUS_UNSUPPORTED);
    h.depth = 0U << 3U | 1U;
    check_header(h, TITELLUS_DAMAGED);
    h.depth = 8U << 3U | 1U;
    check_header(h, TITELLUS_DAMAGED);
}

static void check_sizes(void) {
    header h = usual;
    h.side = 1U << 30U;
    check_header(h, TITELLUS_TOO_LARGE);
    h = usual;
    h.signature = 0x0A00U; /* where only a container can bring it */
    tit_bits inner = {0};
    put_header(&inner, &h);
    put_bytes(&inner, fast_file + HEADER_BYTES, sizeof fast_file - HEADER_BYTES);
    tit_bits w = {0};
    put_signature(&w);
    put_letter(&w, 't');
    tit_align(&inner);
    put_box(&w, "jxlc", inner.data, inner.len, ANY);
    tit_drop(inner.data);
    check_status(&w, TITELLUS_DAMAGED);
}

typedef struct odd_file {
    const uint8_t *data;
    size_t size;
    titellus_status status;
    uint8_t first; /* the red of the first pixel */
} odd_file;

static void check_odd_files(void) {
    static const odd_file files[] = {
        {copied_leaves, sizeof copied_leaves, TITELLUS_OK, 5U},
        {high_split, sizeof high_split, TITELLUS_OK, 1U},
        {zero_logs, sizeof zero_logs, TITELLUS_OK, 0U},
        {zero_rest, sizeof zero_rest, TITELLUS_OK, 1U},
        {long_number, sizeof long_number, TITELLUS_DAMAGED, 0U},
        {high_number, sizeof high_number, TITELLUS_DAMAGED, 0U},
        {far_symbol, sizeof far_symbol, TITELLUS_DAMAGED, 0U},
        {far_list, sizeof far_list, TITELLUS_DAMAGED, 0U},
        {far_property, sizeof far_property, TITELLUS_UNSUPPORTED, 0U},
        {late_source, sizeof late_source, TITELLUS_DAMAGED, 0U},
        {raw_below, sizeof raw_below, TITELLUS_DAMAGED, 0U},
        {hidden_preview, sizeof hidden_preview, TITELLUS_DAMAGED, 0U},
        {shifted_preview, sizeof shifted_preview, TITELLUS_DAMAGED, 0U},
        {placed_preview, sizeof placed_preview, TITELLUS_DAMAGED, 0U},
        {kept_preview, sizeof kept_preview, TITELLUS_DAMAGED, 0U},
        {added_preview, sizeof added_preview, TITELLUS_DAMAGED, 0U},
        {high_product, sizeof high_product, TITELLUS_UNSUPPORTED, 0U},
        {high_sum, sizeof high_sum, TITELLUS_UNSUPPORTED, 0U},
        {high_mix, sizeof high_mix, TITELLUS_UNSUPPORTED, 0U},
    };
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        const odd_file *f = &files[i];
        CHECK(read_whole(f->data, f->size) == f->status);
        titellus_reader *reader;
        if (f->status == TITELLUS_OK) {
            uint8_t pixel[4];
            CHECK(titellus_reader_open(f->data, f->size, NULL, &reader) == TITELLUS_OK);
            CHECK(titellus_reader_read(reader, (titellus_rectangle){.width = 1U, .height = 1U}, TITELLUS_RGBA, pixel,
                                       sizeof pixel) == TITELLUS_OK);
            CHECK(pixel[0] == f->first);
            titellus_reader_close(reader);
        }
    }
    CHECK(read_whole(early_source, sizeof early_source) == TITELLUS_OK);
}

/* Sound files that a reader which takes them for pages of the usual kind gets wrong, and the red of a pixel there. */
static void check_odd_pages(void) {
    enum { ACROSS = 32, DOWN = 16 };
    static const struct {
        const uint8_t *data;
        size_t size;
        uint32_t x;
        uint32_t y;
        uint8_t red;
    } cases[] = {
        {long_mode, sizeof long_mode, 16U, 12U, 29U},
        {long_mode, sizeof long_mode, 29U, 8U, 20U},
        {built_in_colours, sizeof built_in_colours, 0U, 0U, 42U},
        {built_in_colours, sizeof built_in_colours, 31U, 15U, 42U},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        uint8_t pixels[DOWN][ACROSS][4];
        CHECK(titellus_read(cases[i].data, cases[i].size, NULL, TITELLUS_RGBA, pixels[0][0], sizeof pixels[0]) ==
              TITELLUS_OK);
        CHECK(pixels[cases[i].y][cases[i].x][0] == cases[i].red);
    }
}

/* Rows of 512 pixels in four groups, whose numbers go to the limits of what vectors hold. */
static void check_row(const uint8_t *data, size_t size, uint32_t want) {
    enum { LENGTH = 512 };
    uint8_t pixels[LENGTH * 4];
    CHECK(titellus_read(data, size, NULL, TITELLUS_RGBA, pixels, sizeof pixels) == TITELLUS_OK);
    uint32_t hash = 2166136261U;
    for (size_t i = 0; i < sizeof pixels; ++i) {
        hash = (hash ^ pixels[i]) * 16777619U;
    }
    CHECK(hash == want);
}

/* Steps that no lossless frame uses have to be positive all the same. */
static void check_low_steps(void) {
    enum { STEP = 19 }; /* the byte whose upper 7 bits start the first one */
    static const struct {
        uint16_t half;
        titellus_status status;
    } cases[] = {
        {0x3C00U, TITELLUS_OK},      {0x0016U, TITELLUS_OK},
        {0x0015U, TITELLUS_DAMAGED}, /* as small as it may be */
        {0x0000U, TITELLUS_DAMAGED}, {0x7C00U, TITELLUS_DAMAGED},
        {0x7E00U, TITELLUS_DAMAGED},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        uint8_t copy[sizeof low_steps];
        memcpy(copy, low_steps, sizeof copy);
        copy[STEP] = (uint8_t)((copy[STEP] & 1U) | (uint32_t)cases[i].half << 1U);
        copy[STEP + 1] = (uint8_t)(cases[i].half >> 7U);
        CHECK(read_whole(copy, sizeof copy) == cases[i].status);
    }
}

/* Whatever a file is cut to, that is what is wrong with it. */
static void check_fronts(void) {
    for (size_t size = 0; size < sizeof profile_front; ++size) {
        CHECK(read_whole(profile_front, size) == TITELLUS_CUT_OFF);
    }
    for (size_t size = 0; size < sizeof passes_front; ++size) {
        CHECK(read_whole(passes_front, size) == TITELLUS_CUT_OFF);
    }
}

/* What is missing at the end is noticed by whole readings, while a part that does not need it can be read. */
static void check_missing_end(const uint8_t *data, size_t size) {
    CHECK(read_whole(data, size) == TITELLUS_OK);
    CHECK(read_whole(data, size - 1U) == TITELLUS_CUT_OFF);
    titellus_reader *reader;
    uint8_t pixel[4];
    CHECK(titellus_reader_open(data, size - 1U, NULL, &reader) == TITELLUS_OK);
    const titellus_rectangle first = {.width = 1U, .height = 1U};
    CHECK(titellus_reader_read(reader, first, TITELLUS_RGBA, pixel, sizeof pixel) == TITELLUS_OK);
    titellus_reader_close(reader);
}

int main(void) {
    check_containers();
    check_part_numbers();
    check_box_sizes();
    check_many_parts();
    check_colours();
    check_brightness();
    check_depths();
    check_sizes();
    check_odd_files();
    check_odd_pages();
    check_row(crossing_copy, sizeof crossing_copy, 0xE816731DU);
    check_row(large_repeat, sizeof large_repeat, 0xBDFA7B45U);
    check_row(steep_up, sizeof steep_up, 0xF7855DC5U);
    check_row(steep_right, sizeof steep_right, 0xF7855DC5U);
    check_row(steep_left, sizeof steep_left, 0xF7855DC5U);
    check_row(wide_palette, sizeof wide_palette, 0x967A3DC5U);
    check_low_steps();
    check_fronts();
    check_missing_end(wide_frame, sizeof wide_frame);
    check_missing_end(zero_delta, sizeof zero_delta);
    return 0;
}
