#include <lib/jxl/enc_fast_lossless.h>

#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>

#include "../bench.h"

extern "C" const bench_codec bench_fjxl;

static const char *version() {
    return "0.13.0";
}

/* Threads that live for one call, as the program beside the encoder starts them. */
static void run_threads(void *opaque, void *work, void fun(void *, size_t), size_t count) {
    std::atomic<size_t> next{0};
    auto loop = [&] {
        for (size_t i = next++; i < count; i = next++) {
            fun(work, i);
        }
    };
    std::vector<std::thread> threads;
    for (uint32_t i = 1; i < *static_cast<const uint32_t *>(opaque) && i < count; ++i) {
        threads.emplace_back(loop);
    }
    loop();
    for (std::thread &thread : threads) {
        thread.join();
    }
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    uint32_t threads = task->threads;
    out->size = JxlFastLosslessEncode(picture->pixels, picture->width, size_t{picture->width} * picture->channels,
                                      picture->height, picture->channels, 8, false, task->level, &out->data, &threads,
                                      threads > 1 ? run_threads : nullptr);
    return out->size > 0 ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_fjxl = {
    .version = version,
    .reader = bench_jxl_reader,
    .revision = 1,
    .write = write_picture,
    .read = bench_read_jxl,
};
