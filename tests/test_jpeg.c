#include "titellus-jpeg.h"

#include <stdatomic.h>
#include <string.h>

#include "../jpeg/ac_read.h"
#include "../jpeg/brotli_read.h"
#include "../jpeg/brotli_write.h"
#include "../jpeg/jpeg_parse.h"
#include "../jpeg/recipe.h"
#include "check.h"
#include "make_jpeg.h"
#include "memory.h"
#include "tiny_jpeg_files.h"

/*
 * JPEG files of all kinds are drawn, written as JPEG XL and restored, whole, cut off, broken, stopped and with little
 * memory. The arguments choose others: a first number and how many.
 */
enum {
    PLANS = 60,
    MOST_SIDE = 90,
    LARGE_SIDE = 700, /* more than one group */
    CUTS = 40,
    BREAKS = 120, /* of each file */
    MEMORY_STEPS = 24,
    LITTLE_MEMORY = 1 << 26,
};

static uint32_t next(uint32_t *random) {
    *random ^= *random << 13U;
    *random ^= *random >> 17U;
    *random ^= *random << 5U;
    return *random >> 8U;
}

/* A plan for each number, so that a few of them have everything. */
static jpeg_plan plan_of(uint32_t number) {
    uint32_t r = number * 2654435761U + 1U;
    const uint32_t shape = number % 5U;
    jpeg_plan p = {.components = (shape == 0U) ? 1U : 3U, .scans = (made_scans)(number / 5U % MADE_SCAN_KINDS)};
    p.across = (shape == 1U || shape == 2U) ? 2U : 1U;
    p.down = (shape == 1U || shape == 3U) ? 2U : 1U;
    const uint32_t most = (number % 10U == 7U) ? LARGE_SIDE : MOST_SIDE;
    p.width = 1U + next(&r) % most;
    p.height = 1U + next(&r) % most;
    p.interval = (next(&r) % 3U == 0U) ? 1U + next(&r) % 9U : 0U;
    p.detail = next(&r) % 9U;
    p.is_rgb = shape == 4U && next(&r) % 2U == 0U;
    p.shares_quants = next(&r) % 3U == 0U;
    p.has_wide_quants = next(&r) % 6U == 0U;
    p.has_idle_runs = next(&r) % 4U == 0U;
    p.has_early_ends = next(&r) % 3U == 0U;
    p.has_odd_padding = next(&r) % 4U == 0U;
    p.has_notes = next(&r) % 3U == 0U;
    p.has_odd_bytes = next(&r) % 4U == 0U;
    if (next(&r) % 3U == 0U) { /* chroma of the same size, or with fewer rows or columns only */
        p.other_across = p.across;
        p.other_down = (p.across == 1U) ? p.down : 1U;
    }
    return p;
}

typedef struct bytes {
    uint8_t *data;
    size_t size;
} bytes;

static bytes write_file(bytes jpeg, uint32_t threads) {
    bytes file = {0};
    const titellus_jpeg_options options = {.threads = threads};
    CHECK(titellus_jpeg_write(jpeg.data, jpeg.size, &options, &file.data, &file.size) == TITELLUS_JPEG_OK);
    return file;
}

static bool is_same(bytes a, bytes b) {
    return a.size == b.size && memcmp(a.data, b.data, a.size) == 0;
}

/* The same file comes from any number of threads, and the same JPEG from it. */
static void check_way(bytes jpeg) {
    const bytes file = write_file(jpeg, 1U);
    const bytes again = write_file(jpeg, 3U);
    CHECK(is_same(file, again));
    for (uint32_t threads = 0; threads < 3U; ++threads) {
        const titellus_jpeg_options options = {.threads = threads};
        bytes back = {0};
        CHECK(titellus_jpeg_restore(file.data, file.size, &options, &back.data, &back.size) == TITELLUS_JPEG_OK);
        CHECK(is_same(back, jpeg));
        titellus_jpeg_free(back.data);
    }
    titellus_jpeg_free(file.data);
    titellus_jpeg_free(again.data);
}

static bytes copy_part(bytes from, size_t size) {
    bytes part = {.data = malloc(size + 1U), .size = size}; /* of its own, so that reading behind it is found */
    CHECK(part.data != NULL);
    part.data = realloc(part.data, (size > 0U) ? size : 1U);
    CHECK(part.data != NULL);
    memcpy(part.data, from.data, size);
    return part;
}

/* Either call may take what it gets, but must end, and well. What it takes has to come back. */
static titellus_jpeg_status try_write(bytes jpeg) {
    const titellus_jpeg_options options = {.threads = 1U, .memory = LITTLE_MEMORY};
    bytes file = {0};
    const titellus_jpeg_status status = titellus_jpeg_write(jpeg.data, jpeg.size, &options, &file.data, &file.size);
    CHECK((status == TITELLUS_JPEG_OK) == (file.data != NULL));
    CHECK(status != TITELLUS_JPEG_NOT_EXACT);
    titellus_jpeg_free(file.data);
    return status;
}

static titellus_jpeg_status try_restore(bytes file) {
    const titellus_jpeg_options options = {.threads = 1U, .memory = LITTLE_MEMORY};
    bytes jpeg = {0};
    const titellus_jpeg_status status = titellus_jpeg_restore(file.data, file.size, &options, &jpeg.data, &jpeg.size);
    CHECK((status == TITELLUS_JPEG_OK) == (jpeg.data != NULL));
    titellus_jpeg_free(jpeg.data);
    return status;
}

static void check_cuts(bytes jpeg, size_t end, bytes file) {
    for (uint32_t i = 0; i < CUTS; ++i) {
        const bytes some = copy_part(jpeg, end * i / CUTS);
        CHECK(try_write(some) != TITELLUS_JPEG_OK);
        free(some.data);
        const bytes other = copy_part(file, file.size * i / CUTS);
        CHECK(try_restore(other) != TITELLUS_JPEG_OK);
        free(other.data);
    }
}

static void break_some(bytes b, uint32_t *random) {
    const uint32_t count = 1U + next(random) % 3U;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t place = next(random);
        const size_t at = (place % 4U != 0U) ? place % b.size : place % ((b.size < 700U) ? b.size : 700U);
        b.data[at] = (uint8_t)((place % 3U == 0U) ? next(random) : b.data[at] ^ 1U << next(random) % 8U);
    }
}

static void check_breaks(bytes jpeg, bytes file, uint32_t seed) {
    uint32_t random = seed * 2654435761U | 1U;
    for (uint32_t i = 0; i < BREAKS; ++i) {
        const bytes some = copy_part((i % 2U == 0U) ? jpeg : file, (i % 2U == 0U) ? jpeg.size : file.size);
        break_some(some, &random);
        (void)((i % 2U == 0U) ? try_write(some) : try_restore(some));
        free(some.data);
    }
}

typedef struct stopper {
    _Atomic uint32_t left; /* times that it still says to go on */
} stopper;

static bool ask(void *context) {
    stopper *s = context;
    uint32_t left = atomic_load(&s->left);
    while (left > 0U && !atomic_compare_exchange_weak(&s->left, &left, left - 1U)) {
    }
    return left == 0U;
}

/* Stops both ways at each question in turn, and then lets them have more and more memory. */
static void check_stops(bytes jpeg, bytes file, uint32_t threads) {
    for (uint32_t way = 0; way < 2U; ++way) {
        titellus_jpeg_status status = TITELLUS_JPEG_CANCELLED;
        const bytes from = (way == 0U) ? jpeg : file;
        const bytes want = (way == 0U) ? file : jpeg;
        for (uint32_t steps = 0; status != TITELLUS_JPEG_OK; steps += 1U + steps / 8U) {
            stopper stop = {.left = steps};
            const titellus_jpeg_options options = {.threads = threads, .cancelled = ask, .cancel_context = &stop};
            bytes to = {0};
            status = (way == 0U) ? titellus_jpeg_write(from.data, from.size, &options, &to.data, &to.size)
                                 : titellus_jpeg_restore(from.data, from.size, &options, &to.data, &to.size);
            CHECK(status == TITELLUS_JPEG_CANCELLED || (status == TITELLUS_JPEG_OK && is_same(to, want)));
            CHECK(steps > 0U || status == TITELLUS_JPEG_CANCELLED);
            titellus_jpeg_free(to.data);
        }
        status = TITELLUS_JPEG_TOO_LARGE;
        size_t memory = 1U;
        for (uint32_t i = 0; status != TITELLUS_JPEG_OK; ++i, memory += memory / 2U + 1U) {
            const titellus_jpeg_options options = {.threads = threads, .memory = memory};
            bytes to = {0};
            status = (way == 0U) ? titellus_jpeg_write(from.data, from.size, &options, &to.data, &to.size)
                                 : titellus_jpeg_restore(from.data, from.size, &options, &to.data, &to.size);
            CHECK(status == TITELLUS_JPEG_TOO_LARGE || (status == TITELLUS_JPEG_OK && is_same(to, want)));
            CHECK(i < 60U && (i > 0U || status == TITELLUS_JPEG_TOO_LARGE));
            titellus_jpeg_free(to.data);
        }
    }
}

static void check_plan(uint32_t number, bool also_breaks) {
    const jpeg_plan plan = plan_of(number);
    bytes jpeg = {0};
    jpeg.data = make_jpeg(&plan, number, &jpeg.size);
    check_way(jpeg);
    if (also_breaks) {
        const bytes file = write_file(jpeg, 1U);
        const size_t end = jpeg.size - (plan.has_odd_bytes ? 14U : 0U);
        check_cuts(jpeg, end, file);
        check_breaks(jpeg, file, number);
        if (plan.width < MOST_SIDE) {
            check_stops(jpeg, file, 1U + number % 2U);
        }
        titellus_jpeg_free(file.data);
    }
    free(jpeg.data);
}

static size_t find_marker(bytes jpeg, uint32_t marker) {
    size_t at = 2;
    while (jpeg.data[at] != 0xFFU || jpeg.data[at + 1U] != marker) {
        at += 1U;
        CHECK(at + 1U < jpeg.size);
    }
    return at;
}

/* Kinds of files that JPEG XL has no place for, each made by one change of a good one. */
static void check_refusals(void) {
    const jpeg_plan plan = {.width = 40, .height = 30, .components = 3, .across = 1, .down = 1, .detail = 4};
    bytes jpeg = {0};
    jpeg.data = make_jpeg(&plan, 1U, &jpeg.size);
    const size_t frame = find_marker(jpeg, 0xC0U);
    const struct {
        size_t at;
        uint8_t value;
        titellus_jpeg_status status;
    } changes[] = {
        {0, 0x89U, TITELLUS_JPEG_NOT_JPEG},
        {frame + 1U, 0xC9U, TITELLUS_JPEG_UNSUPPORTED}, /* arithmetic codes */
        {frame + 1U, 0xC3U, TITELLUS_JPEG_UNSUPPORTED}, /* lossless */
        {frame + 4U, 12U, TITELLUS_JPEG_UNSUPPORTED}, /* bits */
        {frame + 9U, 4U, TITELLUS_JPEG_UNSUPPORTED}, /* components */
        {frame + 11U, 0x41U, TITELLUS_JPEG_UNSUPPORTED}, /* sampling */
        {frame + 14U, 0x21U, TITELLUS_JPEG_UNSUPPORTED}, /* more chroma than luma */
        {frame + 7U, 0xFFU, TITELLUS_JPEG_CUT_OFF}, /* width */
        {frame + 12U, 3U, TITELLUS_JPEG_DAMAGED}, /* a table that is missing */
    };
    CHECK(try_write(jpeg) == TITELLUS_JPEG_OK);
    for (uint32_t i = 0; i < sizeof changes / sizeof *changes; ++i) {
        const uint8_t before = jpeg.data[changes[i].at];
        jpeg.data[changes[i].at] = changes[i].value;
        CHECK(try_write(jpeg) == changes[i].status);
        jpeg.data[changes[i].at] = before;
    }
    CHECK(try_restore(jpeg) == TITELLUS_JPEG_NOT_JXL);
    CHECK(try_restore((bytes){.data = (uint8_t[]){0xFFU, 0x0AU, 0U, 0U, 0U, 0U, 0U, 0U}, .size = 8U}) !=
          TITELLUS_JPEG_OK);
    free(jpeg.data);
}

/* A file whose last scan sends the first component again. */
static void check_repeated_scan(void) {
    const jpeg_plan plan = {
        .width = 20, .height = 9, .components = 3, .across = 1, .down = 1, .scans = MADE_SCAN_FOR_EACH, .detail = 2};
    bytes jpeg = {0};
    jpeg.data = make_jpeg(&plan, 3U, &jpeg.size);
    size_t last = jpeg.size - 2U;
    while (jpeg.data[last] != 0xFFU || jpeg.data[last + 1U] != 0xDAU) {
        last -= 1U;
    }
    CHECK(jpeg.data[last + 5U] == 3U && try_write(jpeg) == TITELLUS_JPEG_OK);
    jpeg.data[last + 5U] = 1U;
    CHECK(try_write(jpeg) == TITELLUS_JPEG_UNSUPPORTED);
    free(jpeg.data);
}

/* Puts some bytes into a JPEG file. */
static bytes put_into(bytes jpeg, size_t at, const char *text, size_t size) {
    bytes to = {.data = malloc(jpeg.size + size), .size = jpeg.size + size};
    CHECK(to.data != NULL);
    memcpy(to.data, jpeg.data, at);
    memcpy(to.data + at, text, size);
    memcpy(to.data + at + size, jpeg.data + at, jpeg.size - at);
    return to;
}

/* The file with another recipe, which is its first box behind the two that all files begin with. */
static bytes with_recipe(bytes file, const tij_jpeg *jpeg) {
    enum { AT = 32, HEADER = 8 };
    const uint8_t *box = file.data + AT;
    CHECK(memcmp(box + 4, "jbrd", 4) == 0);
    const size_t end = AT + ((size_t)box[2] << 8U | box[3]);
    tit_bits recipe = {0};
    CHECK(tij_recipe_write(jpeg, &recipe) && recipe.len + HEADER < 1U << 16U);
    bytes to = {.data = malloc(file.size + recipe.len), .size = AT + HEADER + recipe.len + file.size - end};
    CHECK(to.data != NULL);
    memcpy(to.data, file.data, AT + HEADER);
    to.data[AT + 2] = (uint8_t)((recipe.len + HEADER) >> 8U);
    to.data[AT + 3] = (uint8_t)(recipe.len + HEADER);
    memcpy(to.data + AT + HEADER, recipe.data, recipe.len);
    memcpy(to.data + AT + HEADER + recipe.len, file.data + end, file.size - end);
    tit_drop(recipe.data);
    return to;
}

/* A recipe that tells to write every scan again and again, which would make a large JPEG of a small file. */
static void check_repeating_recipe(void) {
    enum { MOST_SCANS = 64 };
    for (uint32_t scans = 0; scans < MADE_SCAN_KINDS; ++scans) {
        const jpeg_plan plan = {.width = 40,
                                .height = 30,
                                .components = 3,
                                .across = 1,
                                .down = 1,
                                .scans = (made_scans)scans,
                                .detail = 4};
        bytes jpeg = {0};
        jpeg.data = make_jpeg(&plan, 1U, &jpeg.size);
        const bytes file = write_file(jpeg, 1U);
        tit_guard guard;
        tit_guard_init(&guard, LITTLE_MEMORY, NULL);
        tit_guard_start(&guard, UINT64_MAX);
        tij_jpeg parts;
        CHECK(tij_jpeg_parse(&guard, jpeg.data, jpeg.size, &parts) == TITELLUS_OK);
        const bytes same = with_recipe(file, &parts);
        CHECK(is_same(same, file));

        tij_jpeg twice = parts;
        tij_scan list[2 * MOST_SCANS];
        uint8_t markers[4 * MOST_SCANS];
        CHECK(parts.scan_count <= MOST_SCANS && parts.marker_count + parts.scan_count <= sizeof markers);
        memcpy(list, parts.scans, parts.scan_count * sizeof *list);
        memcpy(list + parts.scan_count, parts.scans, parts.scan_count * sizeof *list);
        memcpy(markers, parts.markers, parts.marker_count - 1U);
        memset(markers + parts.marker_count - 1U, TIJ_SCAN, parts.scan_count);
        twice.marker_count += parts.scan_count;
        twice.scan_count += parts.scan_count;
        markers[twice.marker_count - 1U] = TIJ_END;
        twice.scans = list;
        twice.markers = markers;
        const bytes other = with_recipe(file, &twice);
        CHECK(try_restore(other) == TITELLUS_JPEG_DAMAGED);

        tij_jpeg_close(&guard, &parts);
        titellus_jpeg_free(file.data);
        free(same.data);
        free(other.data);
        free(jpeg.data);
    }
}

/* Many scans of a few bytes, each of which goes over a large picture, are more work than such a file may ask for. */
static void check_many_scans(void) {
    enum { SIDE = 4096, BLOCKS = SIDE / 8 * (SIDE / 8), SCANS = 189, SCAN_BYTES = 10 + 30, FRONT = 256 };
    /* clang-format off */
    static const uint8_t tables[] = {
        0xFF, 0xC2, 0, 11, 8, SIDE >> 8, 0, SIDE >> 8, 0, 1, 1, 0x11, 0, /* a grey progressive picture */
        0xFF, 0xC4, 0, 20, 0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, /* no difference */
        0xFF, 0xC4, 0, 20, 0x10, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xE0, /* 16384 empty blocks */
        0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 0, 0,
    };
    /* clang-format on */
    bytes jpeg = {.data = calloc(1U, FRONT + BLOCKS / 8 + SCANS * SCAN_BYTES)};
    CHECK(jpeg.data != NULL);
    memcpy(jpeg.data, "\xFF\xD8\xFF\xDB\0\x43", 6);
    memset(jpeg.data + 7, 1, TIJ_COEFFICIENTS);
    memcpy(jpeg.data + 7 + TIJ_COEFFICIENTS, tables, sizeof tables);
    jpeg.size = 7U + TIJ_COEFFICIENTS + sizeof tables + BLOCKS / 8U;
    for (uint32_t i = 0; i < SCANS; ++i) {
        const uint8_t low = (uint8_t)(2U - i / 63U);
        const uint8_t place = (uint8_t)(1U + i % 63U);
        const uint8_t bits = (uint8_t)((i < 63U) ? low : (low + 1U) << 4U | low);
        const uint8_t scan[10] = {0xFF, 0xDA, 0, 8, 1, 1, 0, place, place, bits};
        memcpy(jpeg.data + jpeg.size, scan, sizeof scan);
        jpeg.size += SCAN_BYTES;
    }
    memcpy(jpeg.data + jpeg.size, "\xFF\xD9", 2);
    jpeg.size += 2U;
    CHECK(try_write(jpeg) == TITELLUS_JPEG_TOO_LARGE);
    free(jpeg.data);
}

/* Tables are said again in front of the first scan, as a file may. The recipe has room for 2 to 89 of them. */
static void check_many_tables(void) {
    enum { MOST_TABLES = 89, LENGTHS = 16, FRONT = 5 + LENGTHS, MOST_SYMBOLS = 254 };
    const jpeg_plan plan = {.width = 20, .height = 9, .components = 1, .across = 1, .down = 1, .detail = 2};
    bytes jpeg = {0};
    jpeg.data = make_jpeg(&plan, 3U, &jpeg.size);
    tit_guard guard;
    tit_guard_init(&guard, LITTLE_MEMORY, NULL);
    tij_jpeg parts;
    CHECK(tij_jpeg_parse(&guard, jpeg.data, jpeg.size, &parts) == TITELLUS_OK);
    char table[FRONT + MOST_SYMBOLS + 1] = "\xFF\xC4\0\x14\x13"; /* one code of AC, in a place that no scan uses */
    table[5] = 1;
    for (uint32_t count = parts.huffman_count; count < MOST_TABLES; ++count) {
        const bytes more = put_into(jpeg, find_marker(jpeg, 0xDAU), table, FRONT + 1U);
        free(jpeg.data);
        jpeg = more;
    }
    tij_jpeg_close(&guard, &parts);
    check_way(jpeg);
    const bytes other = put_into(jpeg, find_marker(jpeg, 0xDAU), table, FRONT + 1U);
    CHECK(try_write(other) == TITELLUS_JPEG_UNSUPPORTED);
    free(other.data);
    free(jpeg.data);
    jpeg.data = make_jpeg(&plan, 3U, &jpeg.size);
    table[5] = 0;
    for (uint32_t symbols = MOST_SYMBOLS; symbols <= MOST_SYMBOLS + 1U; ++symbols) { /* all with the longest codes */
        const size_t size = 3U + LENGTHS + symbols;
        table[2] = (char)(size >> 8U);
        table[3] = (char)(size & 255U);
        table[FRONT - 1] = (char)symbols;
        for (uint32_t i = 0; i < symbols; ++i) {
            table[FRONT + i] = (char)i;
        }
        const bytes full = put_into(jpeg, find_marker(jpeg, 0xDAU), table, FRONT + symbols);
        CHECK(try_write(full) == ((symbols == MOST_SYMBOLS) ? TITELLUS_JPEG_OK : TITELLUS_JPEG_UNSUPPORTED));
        free(full.data);
    }
    free(jpeg.data);
}

/* The other numbers that the recipe has little room for. */
static void check_recipe_room(void) {
    enum { MOST_NOTES = 65555 };
    tij_huffman tables[2] = {{.counts = {[1] = 1}}, {.counts = {[1] = 1}}};
    tij_scan scan = {.break_count = MOST_NOTES, .idle_count = MOST_NOTES};
    tij_jpeg jpeg = {.huffman = tables, .huffman_count = 2U, .scans = &scan, .scan_count = 1U};
    CHECK(tij_recipe_fits(&jpeg));
    scan.break_count += 1U;
    CHECK(!tij_recipe_fits(&jpeg));
    scan = (tij_scan){.idle_count = MOST_NOTES + 1};
    CHECK(!tij_recipe_fits(&jpeg));
    scan.idle_count = 0U;
    jpeg.huffman_count = 1U;
    CHECK(!tij_recipe_fits(&jpeg));
}

/*
 * A blank progressive picture with a restart behind every block, in which more than 2^24 bits fill up bytes. They take
 * no room as long as all are set.
 */
static void check_much_padding(void) {
    enum { SIDE = 1536, BLOCKS = SIDE / 8 * (SIDE / 8), SCANS = 66, BLOCK_BYTES = 3, FRONT = 256 };
    /* clang-format off */
    static const uint8_t front[] = {
        0xFF, 0xC2, 0, 11, 8, SIDE >> 8, 0, SIDE >> 8, 0, 1, 1, 0x11, 0,
        0xFF, 0xC4, 0, 20, 0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, /* no difference */
        0xFF, 0xC4, 0, 20, 0x10, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, /* an empty block */
        0xFF, 0xDD, 0, 4, 0, 1,
    };
    /* clang-format on */
    bytes jpeg = {.data = calloc(1U, FRONT + (size_t)SCANS * (10U + BLOCKS * BLOCK_BYTES))};
    CHECK(jpeg.data != NULL);
    memcpy(jpeg.data, "\xFF\xD8\xFF\xDB\0\x43", 6);
    memset(jpeg.data + 7, 1, TIJ_COEFFICIENTS);
    memcpy(jpeg.data + 7 + TIJ_COEFFICIENTS, front, sizeof front);
    jpeg.size = 7U + TIJ_COEFFICIENTS + sizeof front;
    for (uint32_t i = 0; i < SCANS; ++i) {
        const uint8_t place = (uint8_t)((i < 64U) ? i : i - 63U);
        const uint8_t bits = (uint8_t)((i >= 64U) ? 0x10U : (place == 1U || place == 2U) ? 1U : 0U);
        const uint8_t scan[10] = {0xFF, 0xDA, 0, 8, 1, 1, 0, place, place, bits};
        memcpy(jpeg.data + jpeg.size, scan, sizeof scan);
        jpeg.size += sizeof scan;
        for (uint32_t k = 0; k < BLOCKS; ++k) {
            const uint8_t block[BLOCK_BYTES] = {0x7F, 0xFF, (uint8_t)(0xD0U + k % 8U)};
            memcpy(jpeg.data + jpeg.size, block, sizeof block);
            jpeg.size += sizeof block;
        }
        jpeg.size -= 2U; /* no restart behind the last one */
    }
    memcpy(jpeg.data + jpeg.size, "\xFF\xD9", 2);
    jpeg.size += 2U;
    check_way(jpeg);
    jpeg.data[jpeg.size - 3U] = 0x7EU;
    CHECK(try_write(jpeg) == TITELLUS_JPEG_UNSUPPORTED);
    free(jpeg.data);
}

/* A progressive file has to send DC in scans of its own. */
static void check_whole_scan(void) {
    const jpeg_plan plan = {.width = 33, .height = 19, .components = 3, .across = 1, .down = 1, .detail = 3};
    bytes jpeg = {0};
    jpeg.data = make_jpeg(&plan, 1U, &jpeg.size);
    size_t frame = 2;
    while (jpeg.data[frame + 1U] != 0xC0U && jpeg.data[frame + 1U] != 0xC1U) {
        frame += 2U + ((size_t)jpeg.data[frame + 2U] << 8U | jpeg.data[frame + 3U]);
    }
    CHECK(try_write(jpeg) == TITELLUS_JPEG_OK);
    jpeg.data[frame + 1U] = 0xC2U;
    CHECK(try_write(jpeg) == TITELLUS_JPEG_DAMAGED);
    free(jpeg.data);
}

/* An interval may be 0 or said again. One that changes, and bytes before a restart, have no place in the new file. */
static void check_intervals(void) {
    for (uint32_t interval = 0; interval < 4U; interval += 3U) {
        const jpeg_plan plan = {
            .width = 90, .height = 50, .components = 3, .across = 2, .down = 1, .interval = interval};
        bytes jpeg = {0};
        jpeg.data = make_jpeg(&plan, 1U, &jpeg.size);
        size_t scan = 2;
        while (jpeg.data[scan + 1U] != 0xDAU) {
            scan += 2U + ((size_t)jpeg.data[scan + 2U] << 8U | jpeg.data[scan + 3U]);
        }
        char again[] = "\xFF\xDD\0\4\0";
        again[5] = (char)interval;
        const bytes same = put_into(jpeg, scan, again, sizeof again);
        check_way(same);
        const bytes twice = put_into(same, scan, again, sizeof again);
        check_way(twice);
        again[5] = 5;
        const bytes other = put_into(same, scan, again, sizeof again);
        CHECK(try_write(other) == TITELLUS_JPEG_UNSUPPORTED);
        free(same.data);
        free(twice.data);
        free(other.data);
        if (interval > 0U) {
            size_t restart = scan;
            while (jpeg.data[restart] != 0xFFU || jpeg.data[restart + 1U] != 0xD0U) {
                restart += 1U;
            }
            const bytes filled = put_into(jpeg, restart, "\xFF", 1U);
            CHECK(try_write(filled) == TITELLUS_JPEG_UNSUPPORTED);
            free(filled.data);
        }
        free(jpeg.data);
    }
}

/*
 * A group whose only block says that it has 63 coefficients, all of which are zero. Towards its end more are missing
 * than there are places left, for which there is no context. Memory of a guard has some room behind it, so the list of
 * contexts is one of its own here, of the right size, for the sanitizer to see any reading behind it.
 */
static void check_missing_coefficients(void) {
    enum { LOG_ALPHABET = 6, NUMBERS = 1 << LOG_ALPHABET, CODES = 2, MISSING = 63 };
    static const uint8_t data[] = {0U, 0U, TIT_ANS_INITIAL >> 16, 0U}; /* the state, from which no bits are missing */
    static int16_t block[TIJ_COEFFICIENTS];
    static tij_component luma = {.columns = 1U, .rows = 1U, .blocks = block};
    static const uint8_t low[1];
    static tij_ac_frame frame = {.contexts = {.count = 1U, .low_contexts = 1U}, .sets = 1U, .columns = 1U, .rows = 1U};
    tit_ans_slot slots[CODES * NUMBERS];
    for (uint32_t i = 0; i < CODES * NUMBERS; ++i) { /* the first code only knows 0, and the second one MISSING */
        slots[i] = (tit_ans_slot){.other = (i < NUMBERS) ? 0U : MISSING,
                                  .other_freq = TIT_ANS_SCALE,
                                  .other_first = (uint16_t)(i % NUMBERS * (TIT_ANS_SCALE / NUMBERS))};
    }
    tij_ac_pass *pass = &frame.passes[0];
    pass->codes = (tit_codes){.map = malloc(TIJ_CONTEXTS),
                              .contexts = TIJ_CONTEXTS,
                              .count = CODES,
                              .log_alphabet = LOG_ALPHABET,
                              .slots = slots,
                              .configs = {{.split = LOG_ALPHABET}, {.split = LOG_ALPHABET}}};
    CHECK(pass->codes.map != NULL);
    memset(pass->codes.map, 0, TIJ_CONTEXTS);
    memset(pass->codes.map, 1, TIJ_COUNT_CONTEXTS);
    memcpy(pass->orders[1], tij_natural_order, sizeof tij_natural_order);
    frame.components[1] = &luma;
    frame.low = low;
    tit_guard guard;
    tit_guard_init(&guard, LITTLE_MEMORY, NULL);
    tit_guard_start(&guard, UINT64_MAX);
    tit_in in = tit_in_open(data, sizeof data);
    CHECK(tij_ac_read_group(&guard, &in, &frame, pass, 0U) == TITELLUS_DAMAGED);
    free(pass->codes.map);
}

/* Files of other tools: two JPEG XL files of cjxl, and a text that the usual tool for Brotli packed. */
static void check_others(void) {
    for (uint32_t i = 0; i < TINY_JPEG_FILES; ++i) {
        const jpeg_plan plan = tiny_jpeg_plans[i];
        bytes want = {0};
        want.data = make_jpeg(&plan, i + 1U, &want.size);
        bytes got = {0};
        CHECK(titellus_jpeg_restore(tiny_jpeg_files[i].data, tiny_jpeg_files[i].size, NULL, &got.data, &got.size) ==
              TITELLUS_JPEG_OK);
        CHECK(is_same(want, got));
        titellus_jpeg_free(got.data);
        free(want.data);
    }
    tit_guard guard;
    tit_guard_init(&guard, LITTLE_MEMORY, NULL);
    tit_guard_start(&guard, UINT64_MAX);
    bytes got = {0};
    CHECK(tij_brotli_read(&guard, packed_text, sizeof packed_text, sizeof plain_text, &got.data, &got.size) ==
          TITELLUS_OK);
    CHECK(got.size == sizeof plain_text - 1U && memcmp(got.data, plain_text, got.size) == 0);
    tit_guard_free(&guard, got.data);
    CHECK(tij_brotli_read(&guard, packed_text, sizeof packed_text, sizeof plain_text - 2U, &got.data, &got.size) !=
          TITELLUS_OK);
}

/* Streams that no writer here makes: notes at the very end, and bits that fill up the last byte. */
static void check_ends(void) {
    static const struct {
        uint8_t data[4];
        uint32_t size;
        titellus_status status;
    } streams[] = {
        {{0x06U}, 1U, TITELLUS_OK}, /* an empty last block */
        {{0x1AU}, 1U, TITELLUS_OK}, /* the last block has notes of no bytes */
        {{0x5AU, 0x00U, 0x58U}, 3U, TITELLUS_OK}, /* and of one */
        {{0x5AU, 0x00U}, 2U, TITELLUS_CUT_OFF},
        {{0x86U}, 1U, TITELLUS_DAMAGED}, /* a bit behind the end is set */
    };
    for (uint32_t i = 0; i < sizeof streams / sizeof *streams; ++i) {
        tit_guard guard;
        tit_guard_init(&guard, LITTLE_MEMORY, NULL);
        tit_guard_start(&guard, UINT64_MAX);
        bytes got = {0};
        CHECK(tij_brotli_read(&guard, streams[i].data, streams[i].size, 9U, &got.data, &got.size) == streams[i].status);
        CHECK(got.size == 0U);
        tit_guard_free(&guard, got.data);
    }
}

/*
 * A meta-block of a thousand bytes with more than 2^24 commands that give none: each takes a word of four letters
 * without its first four. Blocks of one kind have no length, so nothing may be read to find the next one.
 */
static void check_many_empty_commands(void) {
    enum { COMMANDS = (1 << 24) + 100, COMMAND_BITS = 11, FRONT = 64 };
    tit_bits b = {0};
    CHECK(tit_bits_reserve(&b, FRONT + (size_t)COMMANDS * COMMAND_BITS / 8U));
    tit_put(&b, 0U, 1U); /* the window */
    tit_put(&b, 1U, 4U); /* the last one, not empty, with a length of 16 bits */
    tit_put(&b, 999U, 16U);
    tit_put(&b, 0U, 3U); /* one kind of literals, commands and distances */
    tit_put(&b, 3U, 6U); /* distances with three bits behind them */
    tit_put(&b, 0U, 4U); /* one code for literals and one for distances, each of a single symbol: */
    tit_put(&b, 1U | (uint64_t)'x' << 4U, 12U);
    tit_put(&b, 1U | 130U << 4U, 14U); /* commands insert nothing and copy four letters, */
    tit_put(&b, 1U | 176U << 4U, 13U); /* from a distance of this kind */
    for (uint32_t i = 0; i < COMMANDS; ++i) {
        tit_put(&b, 260U, COMMAND_BITS);
    }
    tit_guard guard;
    tit_guard_init(&guard, LITTLE_MEMORY, NULL);
    tit_guard_start(&guard, UINT64_MAX);
    bytes got = {0};
    CHECK(tij_brotli_read(&guard, b.data, b.len, 1000U, &got.data, &got.size) == TITELLUS_CUT_OFF);
    CHECK(got.size == 0U);
    tit_guard_free(&guard, got.data);
    tit_drop(b.data);
}

/* Bytes that repeat in many ways are packed and unpacked. */
static void check_packing(void) {
    enum { MOST = 70000, KINDS = 6 };
    static const size_t sizes[] = {0, 1, 2, 3, 5, 100, 4000, MOST};
    uint8_t *data = malloc(MOST);
    CHECK(data != NULL);
    uint32_t random = 77U;
    for (uint32_t kind = 0; kind < KINDS; ++kind) {
        for (uint32_t i = 0; i < MOST; ++i) {
            const uint32_t r = next(&random);
            const uint32_t back = 1U + r / 64U % ((i < 20000U) ? i + 1U : 20000U);
            data[i] = (uint8_t)((kind == 0U)                  ? 7U
                                : (kind == 1U)                ? r
                                : (kind == 2U)                ? r % 3U
                                : (kind == 3U)                ? i / 100U
                                : (r % 32U != 0U && i > 300U) ? data[i - ((kind == 4U)  ? 300U
                                                                          : (back < 4U) ? 1U
                                                                                        : 299U)]
                                                              : r);
        }
        for (uint32_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
            tit_bits packed = {0};
            CHECK(tij_brotli_write(data, sizes[i], &packed));
            CHECK(packed.len <= sizes[i] + 8U);
            tit_guard guard;
            tit_guard_init(&guard, LITTLE_MEMORY, NULL);
            tit_guard_start(&guard, UINT64_MAX);
            bytes got = {0};
            const bytes exact = copy_part((bytes){.data = packed.data, .size = packed.len}, packed.len);
            CHECK(tij_brotli_read(&guard, exact.data, exact.size, sizes[i], &got.data, &got.size) == TITELLUS_OK);
            CHECK(got.size == sizes[i] && (got.size == 0U || memcmp(got.data, data, got.size) == 0));
            tit_guard_free(&guard, got.data);
            free(exact.data);
            tit_drop(packed.data);
        }
    }
    free(data);
}

/* Two arguments: the first plan to try, and how many. One: a step; any but 1 leaves out what has over 2^24 parts. */
int main(int count, char **arguments) {
    if (count > 2) {
        const uint32_t first = (uint32_t)strtoul(arguments[1], NULL, 10);
        const uint32_t plans = (uint32_t)strtoul(arguments[2], NULL, 10);
        for (uint32_t i = 0; i < plans; ++i) {
            check_plan(first + i, true);
        }
        return 0;
    }
    const uint32_t step = step_of(count, arguments);
    check_packing();
    check_ends();
    if (step == 1U) {
        check_many_empty_commands();
        check_much_padding();
    }
    check_refusals();
    check_repeated_scan();
    check_repeating_recipe();
    check_many_scans();
    check_many_tables();
    check_recipe_room();
    check_intervals();
    check_whole_scan();
    check_missing_coefficients();
    check_others();
    for (uint32_t i = 0; i < PLANS; i += step) {
        check_plan(i, i % 4U == 0U);
    }
    return 0;
}
