#include <fpnge.h>

#include <cstdlib>

#include "../bench.h"

extern "C" const bench_codec bench_fpnge;

static const char *version() {
    return "731e17d";
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    FPNGEOptions options;
    FPNGEFillOptions(&options, task->level, FPNGE_CICP_NONE);
    size_t capacity = FPNGEOutputAllocSize(1, picture->channels, picture->width, picture->height, &options);
    out->data = static_cast<uint8_t *>(malloc(capacity));
    if (out->data == nullptr) {
        return BENCH_FAILED;
    }
    out->size = FPNGEEncode(1, picture->channels, picture->pixels, picture->width,
                            (size_t)picture->width * picture->channels, picture->height, out->data, capacity, &options);
    return out->size > 0 ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_fpnge = {
    .version = version,
    .reader = bench_png_reader,
    .revision = 2,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = bench_read_png,
};
