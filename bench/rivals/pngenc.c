#include <pngenc.h>
#include <stdlib.h>
#include <string.h>

#include "../bench.h"

extern const bench_codec bench_pngenc;

enum {
    CHUNK_SIZE = 1 << 19, /* that of pngenc_create_encoder_default */
};

static const char *version(void) {
    return "a8adda5";
}

static int append(const void *data, uint32_t count, void *user) {
    bench_bytes *out = user;
    size_t capacity = (size_t)(uintptr_t)out->owner;
    if (capacity - out->size < count) {
        capacity = (capacity + count) * 2;
        uint8_t *larger = realloc(out->data, capacity);
        if (larger == NULL) {
            return 1;
        }
        out->data = larger;
        out->owner = (void *)(uintptr_t)capacity;
    }
    memcpy(out->data + out->size, data, count);
    out->size += count;
    return 0;
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    /* A chunk holds whole rows, each with a byte for its filter. The library counts the bytes of chunks in 32 bits. */
    uint64_t row = (uint64_t)picture->width * picture->channels;
    uint64_t chunk = row + 1 > CHUNK_SIZE ? row + 1 : CHUNK_SIZE;
    if ((chunk + 15) * task->threads > UINT32_MAX) {
        return BENCH_UNSUPPORTED;
    }
    pngenc_image_desc image = {
        .data = picture->pixels,
        .row_stride = (uint32_t)row,
        .width = picture->width,
        .height = picture->height,
        .strategy = (pngenc_compression_strategy)task->level,
        .num_channels = (uint8_t)picture->channels,
        .bit_depth = 8,
    };
    pngenc_encoder encoder = pngenc_create_encoder((int32_t)task->threads, (uint32_t)chunk);
    if (encoder == NULL) {
        return BENCH_FAILED;
    }
    int result = pngenc_encode(encoder, &image, append, out);
    pngenc_destroy_encoder(encoder);
    out->owner = NULL;
    return result == PNGENC_SUCCESS ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_pngenc = {
    .version = version,
    .reader = bench_png_reader,
    .revision = 2,
    .read_most = 1,
    .write = write_picture,
    .read = bench_read_png,
};
