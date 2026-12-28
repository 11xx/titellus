#include <QB3.h>

#include <cstdlib>

#include "../bench.h"

extern "C" const bench_codec bench_qb3;

static const char *version() {
    return "2d71b83";
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    encsp encoder = qb3_create_encoder(picture->width, picture->height, picture->channels, QB3_U8);
    if (encoder == nullptr) {
        return BENCH_UNSUPPORTED;
    }
    qb3_set_encoder_mode(encoder, static_cast<qb3_mode>(task->level));
    out->data = static_cast<uint8_t *>(malloc(qb3_max_encoded_size(encoder)));
    if (out->data != nullptr) {
        out->size = qb3_encode(encoder, picture->pixels, out->data);
    }
    qb3_destroy_encoder(encoder);
    return out->size > 0 ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *, const bench_bytes *file, bench_decoded *out) {
    size_t size[3] = {};
    decsp decoder = qb3_read_start(file->data, file->size, size);
    if (decoder == nullptr) {
        return BENCH_FAILED;
    }
    bool ok = qb3_read_info(decoder);
    out->pixels.size = qb3_decoded_size(decoder);
    out->pixels.data = static_cast<uint8_t *>(malloc(out->pixels.size));
    ok = ok && out->pixels.data != nullptr && qb3_read_data(decoder, out->pixels.data) > 0;
    qb3_destroy_decoder(decoder);
    out->width = static_cast<uint32_t>(size[0]);
    out->height = static_cast<uint32_t>(size[1]);
    out->channels = static_cast<uint32_t>(size[2]);
    return ok ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_qb3 = {
    .version = version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
