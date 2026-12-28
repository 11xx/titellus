#include <rotulus/writer.h>
#include <string.h>

#include "shm.h"

extern const bench_codec bench_rotulus_png;
extern const bench_codec bench_rotulus_jxl;
long bench_rotulus_cores(int name);

static uint32_t threads_wanted = 1;

/*
 * The writers ask the system for the number of processors, count the calling thread too, and use half as many threads
 * as there are processors, up to limits of their own that follow the size of the picture.
 */
long bench_rotulus_cores(int name) {
    (void)name;
    return 2 * (long)threads_wanted;
}

static const char *version(void) {
    return "a4997c6";
}

/* The writers ask for the rows as RGBA, a few at a time. */
static rot_status read_rows(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const bench_picture *picture = context;
    size_t row = (size_t)picture->width * picture->channels;
    for (uint32_t i = 0; i < rows; ++i) {
        const uint8_t *from = picture->pixels + (size_t)(y + i) * row;
        uint8_t *to = rgba + i * stride;
        if (picture->channels == 4) {
            memcpy(to, from, row);
            continue;
        }
        for (size_t x = 0; x < picture->width; ++x) {
            to[x * 4] = from[x * 3];
            to[x * 4 + 1] = from[x * 3 + 1];
            to[x * 4 + 2] = from[x * 3 + 2];
            to[x * 4 + 3] = 255;
        }
    }
    return ROT_OK;
}

static bench_status write_as(const bench_task *task, rot_image_format format, bench_bytes *out) {
    char path[SHM_PATH_SIZE];
    bench_picture picture = *task->picture;
    rot_row_source source = {
        .width = picture.width,
        .height = picture.height,
        .has_unseen = picture.channels == 4,
        .context = &picture,
        .read = read_rows,
    };
    threads_wanted = task->threads;
    shm_path(path, task, "out");
    if (rot_picture_write(path, format, &source) != ROT_OK) {
        return BENCH_FAILED;
    }
    return shm_map(path, out);
}

static bench_status write_png(const bench_task *task, bench_bytes *out) {
    return write_as(task, ROT_FMT_PNG, out);
}

static bench_status write_jxl(const bench_task *task, bench_bytes *out) {
    return write_as(task, ROT_FMT_JXL, out);
}

const bench_codec bench_rotulus_png = {
    .version = version,
    .reader = bench_png_reader,
    .revision = 2,
    .read_most = 1,
    .write = write_png,
    .read = bench_read_png,
};

const bench_codec bench_rotulus_jxl = {
    .version = version,
    .reader = bench_jxl_reader,
    .revision = 2,
    .write = write_jxl,
    .read = bench_read_jxl,
};
