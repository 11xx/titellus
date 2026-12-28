#include <stdlib.h>
#include <tcom.h>

#include "../bench.h"

extern const bench_codec bench_tcom;

static const char *version(void) {
    return "86137bf";
}

/* The writer states no bound for its output. Five bytes for each pixel and some room is above every token it has. */
static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    unsigned dims[3] = {picture->width, picture->height, picture->channels};
    size_t capacity = (size_t)picture->width * picture->height * 5 + 65536;
    out->data = malloc(capacity);
    if (out->data == NULL) {
        return BENCH_FAILED;
    }
    out->size = tcom_words(picture->pixels, picture->size, out->data, capacity, dims, 0);
    return out->size > 0 ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)task;
    unsigned dims[3] = {0};
    size_t size = tcom_words(file->data, file->size, NULL, 0, dims, 1);
    if (size == 0) {
        return BENCH_FAILED;
    }
    out->pixels = (bench_bytes){.data = malloc(size), .size = size};
    if (out->pixels.data == NULL || tcom_words(file->data, file->size, out->pixels.data, size, dims, 1) != size) {
        return BENCH_FAILED;
    }
    out->width = dims[0];
    out->height = dims[1];
    out->channels = dims[2];
    return BENCH_OK;
}

const bench_codec bench_tcom = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
