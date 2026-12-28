#include <zpng.h>
#include <zstd.h>

#include <cstdio>

#include "../bench.h"

extern "C" const bench_codec bench_zpng;

/* The copy of zstd beside the codec is of 2018 and crashes when a current compiler builds it. */
static const char *version() {
    static char text[32];
    snprintf(text, sizeof text, "ead281b+zstd%s", ZSTD_versionString());
    return text;
}

static void release(bench_bytes *bytes) {
    ZPNG_Buffer buffer = {bytes->data, static_cast<unsigned>(bytes->size)};
    ZPNG_Free(&buffer);
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    ZPNG_ImageData image = {};
    if (picture->width > 65535 || picture->height > 65535) {
        return BENCH_UNSUPPORTED;
    }
    image.Buffer = {picture->pixels, static_cast<unsigned>(picture->size)};
    image.BytesPerChannel = 1;
    image.Channels = picture->channels;
    image.WidthPixels = picture->width;
    image.HeightPixels = picture->height;
    image.StrideBytes = picture->width * picture->channels;
    ZPNG_Buffer file = ZPNG_Compress(&image);
    *out = {file.Data, file.Bytes, release, nullptr};
    return file.Data != nullptr ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *, const bench_bytes *file, bench_decoded *out) {
    ZPNG_ImageData image = ZPNG_Decompress({file->data, static_cast<unsigned>(file->size)});
    out->pixels = {image.Buffer.Data, image.Buffer.Bytes, release, nullptr};
    out->width = image.WidthPixels;
    out->height = image.HeightPixels;
    out->channels = image.Channels;
    return image.Buffer.Data != nullptr ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_zpng = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
