#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#include <qoi.h>

#include "../bench.h"

extern const bench_codec bench_qoi;

static const char *version(void) {
    return "ffb2d2c";
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    qoi_desc desc = {
        .width = picture->width,
        .height = picture->height,
        .channels = (unsigned char)picture->channels,
        .colorspace = QOI_SRGB,
    };
    if (picture->height >= QOI_PIXELS_MAX / picture->width) {
        return BENCH_UNSUPPORTED;
    }
    int size = 0;
    out->data = qoi_encode(picture->pixels, &desc, &size);
    out->size = (size_t)size;
    return out->data != NULL ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)task;
    qoi_desc desc;
    out->pixels.data = qoi_decode(file->data, (int)file->size, &desc, 0);
    out->width = desc.width;
    out->height = desc.height;
    out->channels = desc.channels;
    return out->pixels.data != NULL ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_qoi = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
