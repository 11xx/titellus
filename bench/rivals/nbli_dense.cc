#include <cstddef>

#include <NBLI.h>

#include "../bench.h"

extern "C" const bench_codec bench_nbli;

static const char *version() {
    return "6561fc8";
}

static void release(bench_bytes *bytes) {
    delete[] bytes->data;
}

/* The level 1 stands for the switches -g and -a, the densest ones that keep every pixel. */
static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    if (picture->channels != 3 || picture->width > 32000 || picture->height > 32000) {
        return BENCH_UNSUPPORTED;
    }
    bool dense = task->level == 1;
    int16_t loss = 0;
    uint32_t crc = 0;
    out->release = release;
    out->data =
        NBLIcompress(out->size, picture->pixels, true, picture->height, picture->width, dense, dense, loss, crc);
    return out->data != nullptr ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *, const bench_bytes *file, bench_decoded *out) {
    bool is_rgb = false;
    bool golomb = false;
    bool advanced = false;
    int16_t loss = 0;
    uint32_t crc = 0;
    out->pixels.release = release;
    out->pixels.data = NBLIdecompress(file->data, is_rgb, out->height, out->width, golomb, advanced, loss, crc);
    out->channels = is_rgb ? 3 : 1;
    return out->pixels.data != nullptr ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_nbli = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
