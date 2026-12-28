#define QOIR_IMPLEMENTATION
#include <qoir.h>

#include "../bench.h"

extern const bench_codec bench_qoir;

static const char *version(void) {
    return "ce7b583";
}

static void release(bench_bytes *bytes) {
    free(bytes->owner);
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    if (picture->width > 0xFFFFFF || picture->height > 0xFFFFFF) {
        return BENCH_UNSUPPORTED;
    }
    qoir_pixel_buffer pixels = {
        .pixcfg = {picture->channels == 4 ? QOIR_PIXEL_FORMAT__RGBA_NONPREMUL : QOIR_PIXEL_FORMAT__RGB, picture->width,
                   picture->height},
        .data = picture->pixels,
        .stride_in_bytes = (size_t)picture->width * picture->channels,
    };
    qoir_encode_result result = qoir_encode(&pixels, NULL);
    *out = (bench_bytes){result.dst_ptr, result.dst_len, release, result.owned_memory};
    return result.status_message == NULL ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    qoir_decode_options options = {
        .pixfmt = task->picture->channels == 4 ? QOIR_PIXEL_FORMAT__RGBA_NONPREMUL : QOIR_PIXEL_FORMAT__RGB,
    };
    qoir_decode_result result = qoir_decode(file->data, file->size, &options);
    out->pixels = (bench_bytes){result.dst_pixbuf.data, 0, release, result.owned_memory};
    out->width = result.dst_pixbuf.pixcfg.width_in_pixels;
    out->height = result.dst_pixbuf.pixcfg.height_in_pixels;
    out->channels = task->picture->channels;
    return result.status_message == NULL ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_qoir = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
