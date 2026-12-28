#include <fpng.h>

#include <vector>

#include "../bench.h"

extern "C" const bench_codec bench_fpng;

using bytes = std::vector<uint8_t>;

static void release(bench_bytes *out) {
    delete static_cast<bytes *>(out->owner);
}

static bench_bytes hold(bytes *from) {
    return {from->data(), from->size(), release, from};
}

static const char *version() {
    return "9257965";
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    auto *data = new bytes;
    fpng::fpng_init();
    if (!fpng::fpng_encode_image_to_memory(picture->pixels, picture->width, picture->height, picture->channels, *data,
                                           static_cast<uint32_t>(task->level))) {
        delete data;
        return BENCH_FAILED;
    }
    *out = hold(data);
    return BENCH_OK;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    auto *data = new bytes;
    uint32_t channels = 0;
    fpng::fpng_init();
    int error = fpng::fpng_decode_memory(file->data, static_cast<uint32_t>(file->size), *data, out->width, out->height,
                                         channels, task->picture->channels);
    out->channels = task->picture->channels;
    out->pixels = hold(data);
    return error == fpng::FPNG_DECODE_SUCCESS ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_fpng = {
    .version = version,
    .revision = 2,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
