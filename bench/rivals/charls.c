#include <charls/charls.h>
#include <stdlib.h>

#include "../bench.h"

extern const bench_codec bench_charls;

static const char *version(void) {
    return charls_get_version_string();
}

/* Version 2.4.6 loses samples of the fourth channel when pixels are interleaved, so RGBA goes by lines. */
static charls_interleave_mode interleave(const bench_picture *picture) {
    return picture->channels == 4 ? CHARLS_INTERLEAVE_MODE_LINE : CHARLS_INTERLEAVE_MODE_SAMPLE;
}

/* The level is the colour transformation of HP, an extension that few other readers know, or 0 for the standard. */
static charls_jpegls_errc set_up(charls_jpegls_encoder *encoder, const bench_task *task) {
    const bench_picture *picture = task->picture;
    charls_frame_info info = {
        .width = picture->width,
        .height = picture->height,
        .bits_per_sample = 8,
        .component_count = (int32_t)picture->channels,
    };
    charls_jpegls_errc error = charls_jpegls_encoder_set_frame_info(encoder, &info);
    error = error != 0 ? error : charls_jpegls_encoder_set_interleave_mode(encoder, interleave(picture));
    return error != 0
               ? error
               : charls_jpegls_encoder_set_color_transformation(encoder, (charls_color_transformation)task->level);
}

/* One try with a buffer of that size, or with the size that the library estimates when it is 0. */
static charls_jpegls_errc try_writing(const bench_task *task, size_t *capacity, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    charls_jpegls_encoder *encoder = charls_jpegls_encoder_create();
    if (encoder == NULL) {
        return CHARLS_JPEGLS_ERRC_NOT_ENOUGH_MEMORY;
    }
    charls_jpegls_errc error = set_up(encoder, task);
    if (error == 0 && *capacity == 0) {
        error = charls_jpegls_encoder_get_estimated_destination_size(encoder, capacity);
    }
    out->data = error == 0 ? malloc(*capacity) : NULL;
    if (error == 0 && out->data == NULL) {
        error = CHARLS_JPEGLS_ERRC_NOT_ENOUGH_MEMORY;
    }
    error = error != 0 ? error : charls_jpegls_encoder_set_destination_buffer(encoder, out->data, *capacity);
    error = error != 0 ? error : charls_jpegls_encoder_encode_from_buffer(encoder, picture->pixels, picture->size, 0);
    error = error != 0 ? error : charls_jpegls_encoder_get_bytes_written(encoder, &out->size);
    charls_jpegls_encoder_destroy(encoder);
    return error;
}

/* The estimate is no bound: noise can need more, and then the library has to start again. */
static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    if ((task->level != 0 && picture->channels != 3) || picture->width > UINT16_MAX || picture->height > UINT16_MAX) {
        return BENCH_UNSUPPORTED;
    }
    size_t capacity = 0;
    charls_jpegls_errc error = try_writing(task, &capacity, out);
    while (error == CHARLS_JPEGLS_ERRC_DESTINATION_BUFFER_TOO_SMALL) {
        free(out->data);
        capacity *= 2;
        error = try_writing(task, &capacity, out);
    }
    return error == 0 ? BENCH_OK : BENCH_FAILED;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)task;
    charls_frame_info info = {0};
    size_t size = 0;
    charls_jpegls_decoder *decoder = charls_jpegls_decoder_create();
    bool ok = decoder != NULL && charls_jpegls_decoder_set_source_buffer(decoder, file->data, file->size) == 0 &&
              charls_jpegls_decoder_read_header(decoder) == 0 &&
              charls_jpegls_decoder_get_frame_info(decoder, &info) == 0 &&
              charls_jpegls_decoder_get_destination_size(decoder, 0, &size) == 0;
    out->pixels = (bench_bytes){.data = ok ? malloc(size) : NULL, .size = size};
    ok = out->pixels.data != NULL && charls_jpegls_decoder_decode_to_buffer(decoder, out->pixels.data, size, 0) == 0;
    charls_jpegls_decoder_destroy(decoder);
    out->width = info.width;
    out->height = info.height;
    out->channels = (uint32_t)info.component_count;
    return ok ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_charls = {
    .version = version,
    .revision = 2,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
