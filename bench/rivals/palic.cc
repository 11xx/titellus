#define main palic_main
#include <palic.cpp>
#undef main

#include "../bench.h"

extern "C" const bench_codec bench_palic;

static const char *version() {
    return "7e0080d";
}

using bytes = std::vector<uint8_t>;

/* The writer takes a picture that owns its pixels, so the copy into one is part of its time. */
static bench_status write_picture(const bench_task *task, bench_bytes *out) try {
    const bench_picture *picture = task->picture;
    if (picture->channels != 3 || picture->width > UINT16_MAX || picture->height > UINT16_MAX) {
        return BENCH_UNSUPPORTED;
    }
    palic::Image image;
    image.width = static_cast<int>(picture->width);
    image.height = static_cast<int>(picture->height);
    image.rgb.resize(picture->size);
    memcpy(image.rgb.data(), picture->pixels, picture->size);
    auto *file = new bytes(palic::compress(image, static_cast<int>(task->threads)));
    *out = {file->data(), file->size(), [](bench_bytes *from) { delete static_cast<bytes *>(from->owner); }, file};
    return BENCH_OK;
} catch (const std::exception &) {
    return BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) try {
    const auto &data = *static_cast<const bytes *>(file->owner);
    auto *image = new palic::Image(palic::decompress(data, static_cast<int>(task->threads)));
    out->pixels = {image->rgb.data(), image->rgb.size(),
                   [](bench_bytes *from) { delete static_cast<palic::Image *>(from->owner); }, image};
    out->width = static_cast<uint32_t>(image->width);
    out->height = static_cast<uint32_t>(image->height);
    out->channels = 3;
    return BENCH_OK;
} catch (const std::exception &) {
    return BENCH_FAILED;
}

const bench_codec bench_palic = {
    .version = version,
    .revision = 2,
    .write = write_picture,
    .read = read_picture,
};
