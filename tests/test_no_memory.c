/*
 * Lets each request for memory fail in turn while a page is written and read. Built with the functions that give memory
 * wrapped by the linker. With the address sanitizer the library asks for each block by itself, so many more can fail.
 */
#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "draw_page.h"
#include "titellus.h"

static _Atomic int left = -1; /* requests until one fails; below 0 none does */

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *old, size_t size);
void *__real_aligned_alloc(size_t alignment, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *old, size_t size);
void *__wrap_aligned_alloc(size_t alignment, size_t size);

static bool fails(void) {
    const bool is_last = atomic_load(&left) >= 0 && atomic_fetch_sub(&left, 1) == 0;
    errno = is_last ? ENOMEM : errno; /* which the C library itself looks at */
    return is_last;
}

void *__wrap_malloc(size_t size) {
    return fails() ? NULL : __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size) {
    return fails() ? NULL : __real_calloc(count, size);
}

void *__wrap_realloc(void *old, size_t size) {
    return fails() ? NULL : __real_realloc(old, size);
}

void *__wrap_aligned_alloc(size_t alignment, size_t size) {
    return fails() ? NULL : __real_aligned_alloc(alignment, size);
}

/* Until nothing fails any more. What succeeds without all the memory it asked for still has to be right. */
static void run_out(uint32_t seed, uint32_t most_side, uint32_t threads) {
    const titellus_options options = {.threads = threads};
    const titellus_picture page = draw_page(seed, most_side);
    for (int n = 0, is_over = 0; is_over == 0; ++n) {
        uint8_t *file = NULL;
        uint8_t *pixels = NULL;
        size_t size = 0;
        titellus_info info;
        atomic_store(&left, n);
        titellus_status status = titellus_write(&page, &options, &file, &size);
        CHECK(status == TITELLUS_OK || status == TITELLUS_NO_MEMORY);
        if (status == TITELLUS_OK) {
            status = titellus_read_new(file, size, &options, TITELLUS_RGBA, &pixels, &info);
            CHECK(status == TITELLUS_OK || status == TITELLUS_NO_MEMORY);
        }
        is_over = atomic_exchange(&left, -1) >= 0;
        for (size_t i = 0; status == TITELLUS_OK && i < (size_t)page.width * page.height; ++i) {
            uint8_t rgba[4];
            page_pixel(&page, (uint32_t)(i % page.width), (uint32_t)(i / page.width), rgba);
            CHECK(memcmp(rgba, pixels + 4U * i, sizeof rgba) == 0);
        }
        CHECK(is_over == 0 || status == TITELLUS_OK);
        titellus_free(pixels);
        titellus_free(file);
    }
    free((void *)(uintptr_t)page.pixels);
}

int main(int count, char **names) {
    const uint32_t last = (count > 1) ? (uint32_t)atoi(names[1]) : 3U;
    for (uint32_t seed = 1; seed <= last; ++seed) {
        run_out(seed, 300U, 1U + seed % 2U * 2U);
    }
    return 0;
}
