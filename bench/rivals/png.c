#include <png.h>
#include <spng.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "../bench.h"

extern const bench_codec bench_libpng;
extern const bench_codec bench_libspng;

typedef struct cursor {
    const uint8_t *data;
    size_t size;
    size_t at;
} cursor;

static const char *libpng_version(void) {
    return PNG_LIBPNG_VER_STRING "+zlib-ng" ZLIBNG_VERSION;
}

static const char *libspng_version(void) {
    return "0.7.4+zlib-ng" ZLIBNG_VERSION;
}

static void append(png_structp png, png_bytep bytes, size_t count) {
    bench_bytes *out = png_get_io_ptr(png);
    size_t capacity = (size_t)(uintptr_t)out->owner;
    if (capacity - out->size < count) {
        capacity = (capacity + count) * 2;
        uint8_t *larger = realloc(out->data, capacity);
        if (larger == NULL) {
            png_error(png, "out of memory");
        }
        out->data = larger;
        out->owner = (void *)(uintptr_t)capacity;
    }
    memcpy(out->data + out->size, bytes, count);
    out->size += count;
}

static void take(png_structp png, png_bytep bytes, size_t count) {
    cursor *from = png_get_io_ptr(png);
    if (from->size - from->at < count) {
        png_error(png, "the file ends too early");
    }
    memcpy(bytes, from->data + from->at, count);
    from->at += count;
}

static void no_flush(png_structp png) {
    (void)png;
}

static bench_status libpng_write(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png != NULL ? png_create_info_struct(png) : NULL;
    if (info == NULL || setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        free(out->data);
        return BENCH_FAILED;
    }
    png_set_user_limits(png, 0x7fffffff, 0x7fffffff);
    png_set_write_fn(png, out, append, no_flush);
    png_set_compression_level(png, task->level);
    png_set_IHDR(png, info, picture->width, picture->height, 8,
                 picture->channels == 4 ? PNG_COLOR_TYPE_RGB_ALPHA : PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (uint32_t y = 0; y < picture->height; ++y) {
        png_write_row(png, picture->pixels + (size_t)y * picture->width * picture->channels);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    out->owner = NULL;
    return BENCH_OK;
}

static bench_status libpng_read(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)task;
    cursor from = {.data = file->data, .size = file->size};
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png != NULL ? png_create_info_struct(png) : NULL;
    if (info == NULL || setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, NULL);
        free(out->pixels.data);
        return BENCH_FAILED;
    }
    png_set_user_limits(png, 0x7fffffff, 0x7fffffff);
    png_set_read_fn(png, &from, take);
    png_read_info(png, info);
    out->width = png_get_image_width(png, info);
    out->height = png_get_image_height(png, info);
    out->channels = png_get_channels(png, info);
    size_t row = png_get_rowbytes(png, info);
    out->pixels.size = row * out->height;
    out->pixels.data = malloc(out->pixels.size);
    if (out->pixels.data == NULL) {
        png_error(png, "out of memory");
    }
    for (uint32_t y = 0; y < out->height; ++y) {
        png_read_row(png, out->pixels.data + y * row, NULL);
    }
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);
    return BENCH_OK;
}

static bench_status libspng_write(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    spng_ctx *ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    if (ctx == NULL) {
        return BENCH_FAILED;
    }
    struct spng_ihdr header = {
        .width = picture->width,
        .height = picture->height,
        .bit_depth = 8,
        .color_type = picture->channels == 4 ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA : SPNG_COLOR_TYPE_TRUECOLOR,
    };
    int error = spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    error = error != 0 ? error : spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, task->level);
    error = error != 0 ? error : spng_set_ihdr(ctx, &header);
    error =
        error != 0 ? error : spng_encode_image(ctx, picture->pixels, picture->size, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (error == 0) {
        out->data = spng_get_png_buffer(ctx, &out->size, &error);
    }
    spng_ctx_free(ctx);
    return out->data != NULL ? BENCH_OK : BENCH_FAILED;
}

/* The library stops at the name of the last chunk, so its end is looked at here. */
static bool has_end(const bench_bytes *file) {
    static const uint8_t end[] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    return file->size > sizeof end && memcmp(file->data + file->size - sizeof end, end, sizeof end) == 0;
}

bench_status bench_read_png(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    (void)task;
    spng_ctx *ctx = has_end(file) ? spng_ctx_new(0) : NULL;
    if (ctx == NULL) {
        return BENCH_FAILED;
    }
    struct spng_ihdr header;
    size_t size = 0;
    int error = spng_set_png_buffer(ctx, file->data, file->size);
    error = error != 0 ? error : spng_get_ihdr(ctx, &header);
    if (error == 0) {
        out->channels = header.color_type == SPNG_COLOR_TYPE_TRUECOLOR ? 3 : 4;
        int format = out->channels == 3 ? SPNG_FMT_RGB8 : SPNG_FMT_RGBA8;
        error = spng_decoded_image_size(ctx, format, &size);
        out->pixels = (bench_bytes){.data = error == 0 ? malloc(size) : NULL, .size = size};
        if (out->pixels.data != NULL) {
            error = spng_decode_image(ctx, out->pixels.data, size, format, SPNG_DECODE_TRNS);
            /* The pixels can be complete in a file that lacks its end. */
            error = error != 0 ? error : spng_decode_chunks(ctx);
        }
        out->width = header.width;
        out->height = header.height;
    }
    spng_ctx_free(ctx);
    return error == 0 && out->pixels.data != NULL ? BENCH_OK : BENCH_FAILED;
}

const char *bench_png_reader(void) {
    return "libspng-0.7.4+zlib-ng" ZLIBNG_VERSION;
}

const bench_codec bench_libpng = {
    .version = libpng_version,
    .revision = 1,
    .write_most = 1,
    .read_most = 1,
    .write = libpng_write,
    .read = libpng_read,
};

const bench_codec bench_libspng = {
    .version = libspng_version,
    .reader = bench_png_reader,
    .revision = 2,
    .write_most = 1,
    .read_most = 1,
    .write = libspng_write,
    .read = bench_read_png,
};
