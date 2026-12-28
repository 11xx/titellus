#ifndef BENCH_RAW_H
#define BENCH_RAW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A raw picture file holds the four bytes TPIC, then width, height and channels as little-endian 32-bit integers,
 * then the rows from top to bottom, 8 bits for each sample and without padding. Channels are RGB or RGBA. Functions
 * return false on failure and leave a message for people in `why`, which has room for BENCH_WHY_SIZE bytes.
 */
enum {
    BENCH_WHY_SIZE = 256,
};

typedef struct bench_picture {
    uint8_t *pixels;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
} bench_picture;

/* The bytes belong to the caller. An empty file gives a pointer that can be freed. */
bool bench_file_load(const char *path, uint8_t **data, size_t *size, char *why);

bool bench_picture_load(const char *path, bench_picture *picture, char *why);
void bench_picture_free(bench_picture *picture);

/*
 * Compares pixels a reader returned with the picture. Grey stands for three equal samples and a missing alpha for
 * 255, on both sides, so a writer may drop what a picture does not need. Names the first wrong pixel.
 */
bool bench_picture_same(const bench_picture *picture, const uint8_t *pixels, uint32_t channels, char *why);

#endif
