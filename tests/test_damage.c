#include <string.h>
#include <time.h>

#include "titellus.h"

#include "check.h"
#include "damage_case.h"
#include "deep_page.h"
#include "draw_page.h"
#include "make_codes.h"
#include "make_file.h"

/*
 * Broken files of many kinds: sound ones with bytes changed, cut out, doubled or taken from another file, and files
 * that were already wrong before they were coded. test_damage FIRST COUNT tries other ones and tells how they ended.
 */
enum {
    FILES = 60,
    VARIANTS = 24, /* of each file */
    LEARNED = 10, /* files with trees of many leaves */
    PHOTOGRAPHS = 2, /* that this library has written */
    PHOTOGRAPH_SIDE = 700,
    DEEP_PAGES = 21,
    DEEP_SIDE = 200,
    DEEP_PHOTOGRAPHS = 4,
    DEEP_PHOTOGRAPH_SIDE = 540,
    OTHERS = 8, /* sound files that pieces are taken from */
    STATUSES = TITELLUS_UNSUPPORTED + 1,
    MOST_MILLISECONDS = 20000,
};

typedef struct bytes {
    uint8_t *data;
    size_t size;
} bytes;

static bytes copy_of(const made_file *f) {
    bytes b = {.data = malloc(f->size + 1U), .size = f->size};
    CHECK(b.data != NULL);
    memcpy(b.data, f->data, f->size);
    return b;
}

static void change_bytes(maker *m, bytes *b) {
    const uint32_t front = (b->size < 200U || make_chance(m, 2U)) ? (uint32_t)b->size : 200U;
    for (uint32_t i = 1U + make_pick(m, make_chance(m, 2U) ? 2U : 20U); i > 0U; --i) {
        const uint32_t at = make_pick(m, front);
        if (make_chance(m, 2U)) {
            b->data[at] ^= (uint8_t)(1U << make_pick(m, 8U));
        } else {
            b->data[at] = (uint8_t)make_pick(m, 256U);
        }
    }
}

/* Takes a piece out, or puts a piece of this file or of another one over what is there. */
static void move_bytes(maker *m, bytes *b, const made_file *other) {
    const uint32_t at = make_pick(m, (uint32_t)b->size);
    const uint32_t left = (uint32_t)b->size - at;
    const uint32_t size = 1U + make_pick(m, make_chance(m, 2U) ? left : (left < 16U) ? left : 16U);
    if (make_chance(m, 3U)) {
        memmove(b->data + at, b->data + at + size, left - size);
        b->size -= size;
    } else if (size <= other->size && make_chance(m, 2U)) {
        memcpy(b->data + at, other->data + make_pick(m, (uint32_t)(other->size - size) + 1U), size);
    } else {
        memmove(b->data + at, b->data + make_pick(m, (uint32_t)b->size - size + 1U), size);
    }
}

static void damage(maker *m, bytes *b, const made_file *other) {
    for (uint32_t i = 1U + make_pick(m, 2U); i > 0U && b->size > 0U; --i) {
        switch (make_pick(m, 5U)) {
        case 0:
            b->size = make_pick(m, (uint32_t)b->size);
            break;
        case 1:
            move_bytes(m, b, other);
            break;
        default:
            change_bytes(m, b);
            break;
        }
    }
}

/* Processor time, which other programs and pauses do not add to. */
static double now(void) {
    return (double)clock() * 1e3 / CLOCKS_PER_SEC;
}

typedef struct tally {
    uint64_t ends[STATUSES];
    double slowest;
    uint64_t slowest_seed;
} tally;

static void try_file(maker *m, uint64_t seed, bytes *b, tally *t) {
    uint8_t *exact = malloc(b->size + 1U); /* so that reading beyond the end is seen */
    CHECK(exact != NULL);
    memcpy(exact + 1, b->data, b->size);
    const double start = now();
    t->ends[damage_case(exact + 1, b->size, make_pick(m, UINT32_MAX))] += 1U;
    const double took = now() - start;
    if (took > t->slowest) {
        t->slowest = took;
        t->slowest_seed = seed;
    }
    free(exact);
}

static void try_seed(uint64_t seed, bool is_learned, const made_file *others, tally *t) {
    static maker m;
    maker_open(&m, ~seed, 0U);
    const uint32_t rough = (is_learned || make_chance(&m, 2U)) ? 0U : 20U << make_pick(&m, 10U);
    made_file f;
    if (is_learned) {
        made_learned_open(seed, &f);
    } else {
        made_file_open(seed, rough, &f);
    }
    for (uint32_t i = 0; i < VARIANTS; ++i) {
        bytes b = copy_of(&f);
        if (rough == 0U || i > 0U) {
            damage(&m, &b, &others[make_pick(&m, OTHERS)]);
        }
        try_file(&m, seed, &b, t);
        free(b.data);
    }
    made_file_close(&f);
    maker_close(&m);
}

static void try_picture(uint64_t seed, const titellus_picture *picture, const made_file *others, tally *t) {
    static maker m;
    maker_open(&m, ~seed, 0U);
    made_file f = {0};
    CHECK(titellus_write(picture, NULL, &f.data, &f.size) == TITELLUS_OK);
    for (uint32_t i = 0; i < VARIANTS; ++i) {
        bytes b = copy_of(&f);
        damage(&m, &b, &others[make_pick(&m, OTHERS)]);
        try_file(&m, seed, &b, t);
        free(b.data);
    }
    titellus_free(f.data);
    maker_close(&m);
}

/* Large photographs are read in a way of their own, which made files do not reach. */
static void try_photograph(uint64_t seed, const made_file *others, tally *t) {
    const titellus_picture photograph = draw_photograph((uint32_t)seed, PHOTOGRAPH_SIDE);
    try_picture(seed, &photograph, others, t);
    free((void *)(uintptr_t)photograph.pixels);
}

/* Deep and grey pictures, some with colours that numbers or a profile name. */
static void try_deep_page(uint64_t seed, const made_file *others, tally *t) {
    static uint8_t profile[600];
    const uint32_t number = (uint32_t)seed;
    const titellus_picture page = draw_page(number, DEEP_SIDE);
    const titellus_layout layout = (titellus_layout)(TITELLUS_GREY + number % 7U);
    const uint32_t bits = deep_is_wide(layout) ? 8U + number / 7U % 9U : 8U;
    titellus_picture deep = deepen_page(&page, layout, bits, (deep_curve)(number / 3U % DEEP_CURVES));
    make_profile(profile, sizeof profile, deep_is_grey(layout));
    const titellus_colour colours[] = {
        {.primaries = 9U, .transfer = 16U},
        {.profile = profile, .profile_size = sizeof profile},
    };
    deep.colour = (number % 3U < 2U) ? &colours[number % 3U] : NULL;
    try_picture(seed, &deep, others, t);
    free((void *)(uintptr_t)deep.pixels);
    free((void *)(uintptr_t)page.pixels);
}

/* Those are read in a way of their own as well. */
static void try_deep_photograph(uint64_t seed, const made_file *others, tally *t) {
    const uint32_t number = (uint32_t)seed;
    const titellus_picture photograph = draw_photograph(number, DEEP_PHOTOGRAPH_SIDE);
    const titellus_layout layout = (titellus_layout)(TITELLUS_GREY + number * 5U % 7U);
    const uint32_t bits = deep_is_wide(layout) ? 16U - number / 2U % 8U : 8U;
    const titellus_picture deep = deepen_page(&photograph, layout, bits, (deep_curve)(number % DEEP_CURVES));
    try_picture(seed, &deep, others, t);
    free((void *)(uintptr_t)deep.pixels);
    free((void *)(uintptr_t)photograph.pixels);
}

/* As many of a kind for each of the files as there are of it for FILES. */
static uint64_t share_of(uint32_t kind, uint64_t files) {
    return (kind * files + FILES - 1U) / FILES;
}

int main(int count, char **values) {
    const uint64_t first = (count > 1) ? strtoull(values[1], NULL, 10) : 0U;
    const uint64_t files = (count > 2) ? strtoull(values[2], NULL, 10) : (uint64_t)FILES;
    static tally t;
    made_file others[OTHERS];
    for (uint32_t i = 0; i < OTHERS; ++i) {
        made_file_open(UINT64_MAX - i, 0U, &others[i]);
    }
    for (uint64_t seed = first; seed < first + files; ++seed) {
        try_seed(seed, false, others, &t);
    }
    for (uint64_t seed = first; seed < first + share_of(LEARNED, files); ++seed) {
        try_seed(seed, true, others, &t);
    }
    for (uint64_t seed = first; seed < first + share_of(PHOTOGRAPHS, files); ++seed) {
        try_photograph(seed, others, &t);
    }
    for (uint64_t seed = first; seed < first + share_of(DEEP_PAGES, files); ++seed) {
        try_deep_page(seed, others, &t);
    }
    for (uint64_t seed = first; seed < first + share_of(DEEP_PHOTOGRAPHS, files); ++seed) {
        try_deep_photograph(seed, others, &t);
    }
    for (uint32_t i = 0; i < OTHERS; ++i) {
        made_file_close(&others[i]);
    }
    for (uint32_t i = 0; i < (uint32_t)STATUSES && files > FILES; ++i) {
        if (t.ends[i] > 0U) {
            (void)printf("%10llu  %s\n", (unsigned long long)t.ends[i], titellus_status_text((titellus_status)i));
        }
    }
    if (files > FILES) {
        (void)printf("the slowest took %.0f ms, from file %llu\n", t.slowest, (unsigned long long)t.slowest_seed);
    }
    CHECK(t.slowest < (double)MOST_MILLISECONDS);
    return 0;
}
