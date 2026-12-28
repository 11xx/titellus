#include "raw.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

enum {
    HEADER_SIZE = 16,
    SIDE_LIMIT = 1 << 30,
};

typedef struct rgba {
    uint8_t v[4];
} rgba;

bool bench_file_load(const char *path, uint8_t **data, size_t *size, char *why) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        snprintf(why, BENCH_WHY_SIZE, "cannot open the file: %s", strerror(errno));
        return false;
    }
    uint8_t *bytes = NULL;
    long length = -1;
    if (fseek(file, 0, SEEK_END) == 0) {
        length = ftell(file);
    }
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        snprintf(why, BENCH_WHY_SIZE, "cannot measure the file");
        goto fail;
    }
    bytes = malloc((size_t)length + 1);
    if (bytes == NULL) {
        snprintf(why, BENCH_WHY_SIZE, "not enough memory for the file");
        goto fail;
    }
    if (fread(bytes, 1, (size_t)length, file) != (size_t)length) {
        snprintf(why, BENCH_WHY_SIZE, "cannot read the whole file");
        goto fail;
    }
    fclose(file);
    *data = bytes;
    *size = (size_t)length;
    return true;
fail:
    free(bytes);
    fclose(file);
    return false;
}

static uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* A copy that nobody can change, so a writer that draws into its input does not pass by changing what it is compared
 * with. */
static uint8_t *protect(const uint8_t *data, size_t size) {
    void *copy = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (copy == MAP_FAILED) {
        return NULL;
    }
    memcpy(copy, data, size);
    return mprotect(copy, size, PROT_READ) == 0 ? copy : NULL;
}

bool bench_picture_load(const char *path, bench_picture *picture, char *why) {
    uint8_t *data = NULL;
    size_t size = 0;
    if (!bench_file_load(path, &data, &size, why)) {
        return false;
    }
    if (size < HEADER_SIZE || memcmp(data, "TPIC", 4) != 0) {
        snprintf(why, BENCH_WHY_SIZE, "not a raw picture file");
        free(data);
        return false;
    }
    uint32_t width = load_le32(data + 4);
    uint32_t height = load_le32(data + 8);
    uint32_t channels = load_le32(data + 12);
    if (width == 0 || height == 0 || width > SIDE_LIMIT || height > SIDE_LIMIT || (channels != 3 && channels != 4) ||
        (uint64_t)width * height != (size - HEADER_SIZE) / channels || (size - HEADER_SIZE) % channels != 0) {
        snprintf(why, BENCH_WHY_SIZE, "header says %u x %u with %u channels, which does not fit %zu bytes", width,
                 height, channels, size);
        free(data);
        return false;
    }
    uint8_t *pixels = protect(data + HEADER_SIZE, size - HEADER_SIZE);
    free(data);
    if (pixels == NULL) {
        snprintf(why, BENCH_WHY_SIZE, "out of memory");
        return false;
    }
    *picture = (bench_picture){
        .pixels = pixels,
        .size = size - HEADER_SIZE,
        .width = width,
        .height = height,
        .channels = channels,
    };
    return true;
}

void bench_picture_free(bench_picture *picture) {
    munmap(picture->pixels, picture->size);
    *picture = (bench_picture){0};
}

static rgba pixel_at(const uint8_t *p, uint32_t channels) {
    switch (channels) {
    case 1:
        return (rgba){{p[0], p[0], p[0], 255}};
    case 2:
        return (rgba){{p[0], p[0], p[0], p[1]}};
    case 3:
        return (rgba){{p[0], p[1], p[2], 255}};
    default:
        return (rgba){{p[0], p[1], p[2], p[3]}};
    }
}

bool bench_picture_same(const bench_picture *picture, const uint8_t *pixels, uint32_t channels, char *why) {
    if (channels == picture->channels && memcmp(pixels, picture->pixels, picture->size) == 0) {
        return true;
    }
    if (channels < 1 || channels > 4) {
        snprintf(why, BENCH_WHY_SIZE, "the reader gave %u channels", channels);
        return false;
    }
    size_t count = (size_t)picture->width * picture->height;
    for (size_t i = 0; i < count; ++i) {
        rgba want = pixel_at(picture->pixels + i * picture->channels, picture->channels);
        rgba got = pixel_at(pixels + i * channels, channels);
        if (memcmp(want.v, got.v, sizeof want.v) != 0) {
            snprintf(why, BENCH_WHY_SIZE, "pixel x=%zu y=%zu is %u,%u,%u,%u and should be %u,%u,%u,%u",
                     i % picture->width, i / picture->width, got.v[0], got.v[1], got.v[2], got.v[3], want.v[0],
                     want.v[1], want.v[2], want.v[3]);
            return false;
        }
    }
    return true;
}
