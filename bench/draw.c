#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pictures.h"

typedef struct drawing {
    const char *name;
    bench_content content;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
} drawing;

static const drawing drawings[] = {
    {"interface", BENCH_INTERFACE, 2560, 1440, 3}, {"interface-alpha", BENCH_INTERFACE, 1601, 903, 4},
    {"text", BENCH_TEXT, 2560, 1440, 3},           {"terminal", BENCH_DARK, 2560, 1440, 3},
    {"photo", BENCH_PHOTO, 2560, 1440, 3},         {"map", BENCH_MAP, 2560, 1440, 3},
    {"longtext", BENCH_TEXT, 1200, 16000, 3},
};

static void store_le32(uint8_t *p, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) {
        p[i] = (uint8_t)(v >> (8U * i));
    }
}

/* An alpha that changes smoothly in the upper half and in steps below, with fully transparent pixels in both. */
static uint8_t alpha_at(uint32_t x, uint32_t y, uint32_t height) {
    if (y < height / 2) {
        return (uint8_t)((x + y) / 4U);
    }
    return (x / 100U + y / 100U) % 3U == 0 ? 0 : 255;
}

static bool draw(const char *directory, const drawing *d) {
    char path[4096];
    int length = snprintf(path, sizeof path, "%s/%s.raw", directory, d->name);
    if (length < 0 || (size_t)length >= sizeof path) {
        return false;
    }
    uint8_t *bgrx = bench_picture(d->content, d->width, d->height);
    size_t count = (size_t)d->width * d->height;
    uint8_t *data = malloc(16 + count * d->channels);
    if (data == NULL) {
        free(bgrx);
        return false;
    }
    memcpy(data, "TPIC", 4);
    store_le32(data + 4, d->width);
    store_le32(data + 8, d->height);
    store_le32(data + 12, d->channels);
    uint8_t *to = data + 16;
    for (size_t i = 0; i < count; ++i, to += d->channels) {
        to[0] = bgrx[i * 4 + 2];
        to[1] = bgrx[i * 4 + 1];
        to[2] = bgrx[i * 4];
        if (d->channels == 4) {
            to[3] = alpha_at((uint32_t)(i % d->width), (uint32_t)(i / d->width), d->height);
        }
    }
    FILE *file = fopen(path, "wb");
    size_t size = 16 + count * d->channels;
    bool ok = file != NULL && fwrite(data, 1, size, file) == size;
    ok = file != NULL && fclose(file) == 0 && ok;
    free(data);
    free(bgrx);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: draw directory\n");
        return 2;
    }
    for (size_t i = 0; i < sizeof drawings / sizeof *drawings; ++i) {
        if (!draw(argv[1], &drawings[i])) {
            fprintf(stderr, "draw: cannot write %s\n", drawings[i].name);
            return 1;
        }
    }
    return 0;
}
