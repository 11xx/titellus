#include <stdio.h>
#include <stdlib.h>
#include <webp/decode.h>
#include <webp/encode.h>

#include "../bench.h"

extern const bench_codec bench_webp;

static const char *version(void) {
    static char text[32];
    int v = WebPGetEncoderVersion();
    snprintf(text, sizeof text, "%d.%d.%d", v >> 16, v >> 8 & 255, v & 255);
    return text;
}

static void release(bench_bytes *bytes) {
    WebPFree(bytes->data);
}

static bool import(WebPPicture *argb, const bench_picture *picture) {
    int stride = (int)(picture->width * picture->channels);
    argb->use_argb = 1;
    argb->width = (int)picture->width;
    argb->height = (int)picture->height;
    return picture->channels == 4 ? WebPPictureImportRGBA(argb, picture->pixels, stride)
                                  : WebPPictureImportRGB(argb, picture->pixels, stride);
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    const bench_picture *picture = task->picture;
    WebPConfig config;
    WebPMemoryWriter writer;
    WebPPicture argb;
    if (picture->width > WEBP_MAX_DIMENSION || picture->height > WEBP_MAX_DIMENSION) {
        return BENCH_UNSUPPORTED;
    }
    if (!WebPConfigInit(&config) || !WebPConfigLosslessPreset(&config, task->level) || !WebPPictureInit(&argb)) {
        return BENCH_FAILED;
    }
    config.exact = 1;
    config.thread_level = task->threads > 1 ? 1 : 0;
    WebPMemoryWriterInit(&writer);
    argb.writer = WebPMemoryWrite;
    argb.custom_ptr = &writer;
    bool ok = import(&argb, picture) && WebPEncode(&config, &argb);
    WebPPictureFree(&argb);
    if (!ok) {
        WebPMemoryWriterClear(&writer);
        return BENCH_FAILED;
    }
    *out = (bench_bytes){.data = writer.mem, .size = writer.size, .release = release};
    return BENCH_OK;
}

static bench_status read_picture(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    int width = 0;
    int height = 0;
    out->channels = task->picture->channels;
    out->pixels.release = release;
    out->pixels.data = out->channels == 4 ? WebPDecodeRGBA(file->data, file->size, &width, &height)
                                          : WebPDecodeRGB(file->data, file->size, &width, &height);
    out->width = (uint32_t)width;
    out->height = (uint32_t)height;
    return out->pixels.data != NULL ? BENCH_OK : BENCH_FAILED;
}

const bench_codec bench_webp = {
    .version = version,
    .revision = 2,
    .write_most = 2,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
