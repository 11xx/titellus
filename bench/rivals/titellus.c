#include <titellus.h>

#include "../bench.h"

extern const bench_codec bench_titellus;

static const char *version(void) {
    return TITELLUS_BENCH_VERSION;
}

static titellus_layout layout_of(uint32_t channels) {
    return (channels == 4U) ? TITELLUS_RGBA : TITELLUS_RGB;
}

static void release(bench_bytes *bytes) {
    titellus_free(bytes->data);
}

static bench_status write_file(const bench_task *task, bench_bytes *out) {
    const bench_picture *from = task->picture;
    const titellus_picture picture = {
        .pixels = from->pixels,
        .stride = (size_t)from->width * from->channels,
        .width = from->width,
        .height = from->height,
        .layout = layout_of(from->channels),
    };
    const titellus_options options = {.threads = task->threads};
    *out = (bench_bytes){.release = release};
    return (titellus_write(&picture, &options, &out->data, &out->size) == TITELLUS_OK) ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_file(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    /* A file without alpha was made from RGB, or from RGBA that is opaque everywhere. */
    const uint32_t channels = task->picture->channels;
    const titellus_options options = {.threads = task->threads};
    uint8_t *pixels;
    titellus_info info;
    if (titellus_read_new(file->data, file->size, &options, layout_of(channels), &pixels, &info) != TITELLUS_OK) {
        return BENCH_FAILED;
    }
    *out = (bench_decoded){
        .pixels = {.data = pixels, .size = (size_t)info.width * channels * info.height, .release = release},
        .width = info.width,
        .height = info.height,
        .channels = channels,
    };
    return BENCH_OK;
}

const bench_codec bench_titellus = {
    .version = version,
    .revision = 2,
    .write = write_file,
    .read = read_file,
};
