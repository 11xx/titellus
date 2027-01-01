#include <stdio.h>
#include <string.h>

#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "cpu.h"
#include "draw_page.h"
#include "titellus.h"

/*
 * What a reading asks the system for stays below the limit of the caller, used or not. The system tells how much that
 * was at most, on Linux; elsewhere, and where a sanitizer keeps memory of its own, there is nothing to look at. And
 * whether a limit is enough does not depend on how the threads happen to run.
 */
#if defined(__SANITIZE_ADDRESS__)
#define IS_WATCHED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define IS_WATCHED 1
#endif
#endif
#ifndef IS_WATCHED
#define IS_WATCHED 0
#endif

enum {
    WIDTH = 1000,
    HEIGHT = 700,
    MEBIBYTE = 1 << 20,
    FIRST_LIMIT = 24, /* in MiB, like the next ones */
    LAST_LIMIT = 100,
    STEP = 4,
    SLACK = 2, /* for what the C library rounds up and keeps */
    PAGES = 3,
    MOST_SIDE = 1900,
    REPEATS = 8,
    NEAR = 1 << 14, /* bytes to which the least limit is searched for */
};

/* The most memory that this process has had, in KiB, or 0 when nobody tells. */
static unsigned long most_memory(void) {
    unsigned long most = 0;
    FILE *status = fopen("/proc/self/status", "r");
    char line[256];
    while (status != NULL && most == 0U && fgets(line, sizeof line, status) != NULL) {
        if (strncmp(line, "VmPeak:", 7U) == 0) {
            most = strtoul(line + 7, NULL, 10);
        }
    }
    if (status != NULL) {
        (void)fclose(status);
    }
    return most;
}

/* In a process of its own, since the most that one has had never goes down. */
static void check_limit(const uint8_t *file, size_t size, size_t limit, const uint8_t *want) {
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child > 0) {
        int result = 0;
        CHECK(waitpid(child, &result, 0) == child && result == 0);
        return;
    }
    static uint8_t pixels[HEIGHT][WIDTH][3];
    const titellus_options options = {.threads = 1U, .memory = limit * MEBIBYTE};
    const unsigned long before = most_memory();
    const titellus_status status = titellus_read(file, size, &options, TITELLUS_RGB, pixels[0][0], sizeof pixels[0]);
    CHECK(status == TITELLUS_OK && memcmp(pixels, want, sizeof pixels) == 0);
    CHECK(IS_WATCHED || most_memory() - before <= (limit + SLACK) * 1024U);
    exit(0);
}

/* Whether so many threads read the page with this limit. */
static bool is_enough(const titellus_picture *page, const uint8_t *file, size_t size, uint32_t threads, size_t limit) {
    const titellus_options options = {.threads = threads, .memory = limit};
    uint8_t *pixels = NULL;
    const titellus_status status = titellus_read_new(file, size, &options, page->layout, &pixels, NULL);
    CHECK(status == TITELLUS_OK || status == TITELLUS_TOO_LARGE);
    titellus_free(pixels);
    return status == TITELLUS_OK;
}

/* The least limit that is enough, about. Every answer on the way has to be the same each time. */
static size_t least_limit(const titellus_picture *page, const uint8_t *file, size_t size, uint32_t threads,
                          uint32_t step) {
    size_t low = 0;
    size_t high = (size_t)LAST_LIMIT * MEBIBYTE;
    while (high - low > NEAR) {
        const size_t middle = low + (high - low) / 2U;
        const bool is_first = is_enough(page, file, size, threads, middle);
        for (uint32_t i = 1; i < REPEATS; i += step) {
            CHECK(is_enough(page, file, size, threads, middle) == is_first);
        }
        low = is_first ? low : middle;
        high = is_first ? middle : high;
    }
    return high;
}

/*
 * Work for several threads is cut in smaller pieces, which one of them could read with less memory than large ones. If
 * that is ever enough it always has to be, so where memory is short they are read one by one. Then several threads need
 * no more than one, and on some pages less.
 */
static bool is_same_answer(const titellus_picture *page, uint32_t step) {
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(page, NULL, &file, &size) == TITELLUS_OK);
    const size_t of_one = least_limit(page, file, size, 1U, step);
    const size_t of_many = least_limit(page, file, size, 8U, step);
    CHECK(of_many <= of_one);
    titellus_free(file);
    return of_many == of_one;
}

static void check_same_answers(const titellus_picture *noise, uint32_t step) {
    for (uint32_t seed = 1; seed <= PAGES; seed += step) {
        const titellus_picture page = draw_page(seed, MOST_SIDE);
        (void)is_same_answer(&page, step);
        free((void *)(uintptr_t)page.pixels);
    }
    CHECK(!is_same_answer(noise, step) || !tit_cpu_has_vectors()); /* without vectors all pieces are single groups */
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    static uint8_t noise[HEIGHT][WIDTH][3];
    uint32_t random = 1U;
    for (uint32_t i = 0; i < HEIGHT * WIDTH * 3U; ++i) {
        random = random * 1103515245U + 12345U;
        noise[i / (WIDTH * 3U)][i / 3U % WIDTH][i % 3U] = (uint8_t)(random >> 20U);
    }
    const titellus_picture picture = {
        .pixels = noise[0][0], .stride = sizeof noise[0], .width = WIDTH, .height = HEIGHT, .layout = TITELLUS_RGB};
    uint8_t *file = NULL;
    size_t size = 0;
    CHECK(titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK);
    for (size_t limit = FIRST_LIMIT; limit <= LAST_LIMIT; limit += STEP * step) {
        check_limit(file, size, limit, noise[0][0]);
    }
    titellus_free(file);
    check_same_answers(&picture, step);
    return 0;
}
