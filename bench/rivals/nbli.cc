#include <cstddef>

#include <fNBLI.h>

#include "../bench.h"

extern "C" const bench_codec bench_fnbli;

static const char *version() {
    return "6561fc8";
}

static void release(bench_bytes *bytes) {
    delete[] bytes->data;
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    if (picture->channels != 3 || picture->width > 32000 || picture->height > 32000) {
        return BENCH_UNSUPPORTED;
    }
    uint32_t crc = 0;
    out->release = release;
    out->data = fNBLIcompress(out->size, picture->pixels, true, picture->height, picture->width, crc);
    return out->data != nullptr ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *, const bench_bytes *file, bench_decoded *out) {
    uint32_t crc = 0;
    bool is_rgb = false;
    out->pixels.release = release;
    out->pixels.data = fNBLIdecompress(file->data, is_rgb, out->height, out->width, crc);
    out->channels = is_rgb ? 3 : 1;
    return out->pixels.data != nullptr ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_fnbli = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
