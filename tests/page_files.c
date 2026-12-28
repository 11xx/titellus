/*
 * page_files <directory> <first page> <pages> <most side> [photographs]: writes random pages, or photographs, as raw
 * pictures and as files, and names each pair in the file "list" there, for programs that compare what a file holds with
 * the picture.
 */
#include <stdio.h>
#include <stdlib.h>

#include "check.h"
#include "draw_page.h"

enum {
    MAX_PATH = 4096,
};

static FILE *open_file(const char *directory, uint32_t seed, const char *ending) {
    char path[MAX_PATH];
    CHECK(snprintf(path, sizeof path, "%s/%u%s", directory, seed, ending) < MAX_PATH);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    return f;
}

static void put_raw(FILE *f, const titellus_picture *page) {
    const uint8_t channels = (page->layout == TITELLUS_RGBA || page->layout == TITELLUS_BGRA) ? 4U : 3U;
    const uint32_t numbers[3] = {page->width, page->height, channels};
    CHECK(fwrite("TPIC", 1, 4, f) == 4U);
    for (uint32_t i = 0; i < 12U; ++i) {
        CHECK(fputc((int)(numbers[i / 4U] >> (i % 4U * 8U) & 255U), f) != EOF);
    }
    for (uint32_t y = 0; y < page->height; ++y) {
        for (uint32_t x = 0; x < page->width; ++x) {
            uint8_t rgba[4];
            page_pixel(page, x, y, rgba);
            CHECK(fwrite(rgba, 1, channels, f) == channels);
        }
    }
    CHECK(fclose(f) == 0);
}

int main(int count, char **arguments) {
    CHECK(count == 5 || count == 6);
    const bool draws_photographs = count == 6;
    const char *directory = arguments[1];
    const uint32_t first = (uint32_t)strtoul(arguments[2], NULL, 10);
    const uint32_t pages = (uint32_t)strtoul(arguments[3], NULL, 10);
    const uint32_t most_side = (uint32_t)strtoul(arguments[4], NULL, 10);
    char path[MAX_PATH];
    CHECK(snprintf(path, sizeof path, "%s/list", directory) < MAX_PATH);
    FILE *list = fopen(path, "ab");
    CHECK(list != NULL);
    for (uint32_t seed = first; seed < first + pages; ++seed) {
        const titellus_picture page = draws_photographs ? draw_photograph(seed, most_side) : draw_page(seed, most_side);
        const titellus_options options = {.threads = 1U + seed % 8U};
        uint8_t *file = NULL;
        size_t size = 0;
        CHECK(titellus_write(&page, &options, &file, &size) == TITELLUS_OK);
        FILE *f = open_file(directory, seed, ".jxl");
        CHECK(fwrite(file, 1, size, f) == size && fclose(f) == 0);
        put_raw(open_file(directory, seed, ".tpic"), &page);
        CHECK(fprintf(list, "%s/%u.jxl\t%s/%u.tpic\n", directory, seed, directory, seed) > 0);
        titellus_free(file);
        free((void *)(uintptr_t)page.pixels);
    }
    CHECK(fclose(list) == 0);
    return 0;
}
