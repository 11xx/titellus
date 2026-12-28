#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <stdio.h>
#include <stdlib.h>

#include "../bench.h"

extern const bench_codec bench_libjxl;

enum {
    FIRST_CAPACITY = 1 << 20,
};

static const char *version(void) {
    static char text[32];
    uint32_t v = JxlEncoderVersion();
    snprintf(text, sizeof text, "%u.%u.%u", v / 1000000, v / 1000 % 1000, v % 1000);
    return text;
}

static bool describe(JxlEncoder *encoder, const bench_picture *picture) {
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = picture->width;
    info.ysize = picture->height;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    if (picture->channels == 4) {
        info.num_extra_channels = 1;
        info.alpha_bits = 8;
    }
    JxlColorEncoding srgb;
    JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);
    if (JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS) {
        return false;
    }
    if (JxlEncoderGetRequiredCodestreamLevel(encoder) == 10 &&
        JxlEncoderSetCodestreamLevel(encoder, 10) != JXL_ENC_SUCCESS) {
        return false;
    }
    return JxlEncoderSetColorEncoding(encoder, &srgb) == JXL_ENC_SUCCESS;
}

/* The level is the effort and a hundred times the decoding speed. */
static bool add_frame(JxlEncoder *encoder, const bench_picture *picture, int level) {
    JxlEncoderFrameSettings *settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
    JxlPixelFormat format = {
        .num_channels = picture->channels,
        .data_type = JXL_TYPE_UINT8,
        .endianness = JXL_NATIVE_ENDIAN,
    };
    return settings != NULL && JxlEncoderSetFrameLossless(settings, JXL_TRUE) == JXL_ENC_SUCCESS &&
           JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_EFFORT, level % 100) == JXL_ENC_SUCCESS &&
           JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_DECODING_SPEED, level / 100) ==
               JXL_ENC_SUCCESS &&
           JxlEncoderAddImageFrame(settings, &format, picture->pixels, picture->size) == JXL_ENC_SUCCESS;
}

static bool drain(JxlEncoder *encoder, bench_bytes *out) {
    size_t capacity = FIRST_CAPACITY;
    uint8_t *data = malloc(capacity);
    size_t used = 0;
    JxlEncoderStatus status = JXL_ENC_NEED_MORE_OUTPUT;
    while (data != NULL && status == JXL_ENC_NEED_MORE_OUTPUT) {
        if (capacity - used < FIRST_CAPACITY / 2) {
            capacity *= 2;
            uint8_t *larger = realloc(data, capacity);
            if (larger == NULL) {
                break;
            }
            data = larger;
        }
        uint8_t *next = data + used;
        size_t room = capacity - used;
        status = JxlEncoderProcessOutput(encoder, &next, &room);
        used = (size_t)(next - data);
    }
    if (status != JXL_ENC_SUCCESS) {
        free(data);
        return false;
    }
    *out = (bench_bytes){.data = data, .size = used};
    return true;
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) {
    JxlEncoder *encoder = JxlEncoderCreate(NULL);
    void *runner = task->threads > 1 ? JxlThreadParallelRunnerCreate(NULL, task->threads) : NULL;
    bool ok = encoder != NULL;
    if (ok && runner != NULL) {
        ok = JxlEncoderSetParallelRunner(encoder, JxlThreadParallelRunner, runner) == JXL_ENC_SUCCESS;
    }
    if (ok) {
        ok = describe(encoder, task->picture) && add_frame(encoder, task->picture, task->level);
    }
    if (ok) {
        JxlEncoderCloseInput(encoder);
        ok = drain(encoder, out);
    }
    JxlEncoderDestroy(encoder);
    if (runner != NULL) {
        JxlThreadParallelRunnerDestroy(runner);
    }
    return ok ? BENCH_OK : BENCH_FAILED;
}

static bool take_events(JxlDecoder *decoder, bench_decoded *out) {
    JxlPixelFormat format = {.data_type = JXL_TYPE_UINT8, .endianness = JXL_NATIVE_ENDIAN};
    for (;;) {
        JxlBasicInfo info;
        size_t size = 0;
        switch (JxlDecoderProcessInput(decoder)) {
        case JXL_DEC_BASIC_INFO:
            if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS) {
                return false;
            }
            out->width = info.xsize;
            out->height = info.ysize;
            out->channels = info.num_color_channels + (info.alpha_bits > 0 ? 1U : 0U);
            format.num_channels = out->channels;
            break;
        case JXL_DEC_NEED_IMAGE_OUT_BUFFER:
            if (out->pixels.data != NULL || JxlDecoderImageOutBufferSize(decoder, &format, &size) != JXL_DEC_SUCCESS) {
                return false;
            }
            out->pixels = (bench_bytes){.data = malloc(size), .size = size};
            if (out->pixels.data == NULL ||
                JxlDecoderSetImageOutBuffer(decoder, &format, out->pixels.data, size) != JXL_DEC_SUCCESS) {
                return false;
            }
            break;
        case JXL_DEC_FULL_IMAGE:
            break;
        case JXL_DEC_SUCCESS:
            return out->pixels.data != NULL;
        default:
            return false;
        }
    }
}

bench_status bench_read_jxl(const bench_task *task, const bench_bytes *file, bench_decoded *out) {
    JxlDecoder *decoder = JxlDecoderCreate(NULL);
    void *runner = task->threads > 1 ? JxlThreadParallelRunnerCreate(NULL, task->threads) : NULL;
    bool ok = decoder != NULL;
    if (ok && runner != NULL) {
        ok = JxlDecoderSetParallelRunner(decoder, JxlThreadParallelRunner, runner) == JXL_DEC_SUCCESS;
    }
    ok = ok && JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
         JxlDecoderSetInput(decoder, file->data, file->size) == JXL_DEC_SUCCESS;
    if (ok) {
        JxlDecoderCloseInput(decoder);
        ok = take_events(decoder, out);
    }
    JxlDecoderDestroy(decoder);
    if (runner != NULL) {
        JxlThreadParallelRunnerDestroy(runner);
    }
    return ok ? BENCH_OK : BENCH_FAILED;
}

const char *bench_jxl_reader(void) {
    static char text[32];
    uint32_t v = JxlDecoderVersion();
    snprintf(text, sizeof text, "libjxl-%u.%u.%u", v / 1000000, v / 1000 % 1000, v % 1000);
    return text;
}

const bench_codec bench_libjxl = {
    .version = version,
    .reader = bench_jxl_reader,
    .revision = 1,
    .write = write_picture,
    .read = bench_read_jxl,
};
