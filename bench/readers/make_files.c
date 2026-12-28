#include <jxl/encode.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Makes the files that check.py cuts and changes, each with the raw picture a reader has to find in it. */
enum {
    WIDTH = 32,
    HEIGHT = 16,
    COUNT = WIDTH * HEIGHT,
    CAPACITY = 1 << 16,
};

typedef struct made {
    const char *name;
    uint32_t channels;
    uint32_t alpha_bits;
    uint32_t frames;
    bool container;
    bool premultiplied;
    JxlExtraChannelType extra;
    uint16_t added; /* to the first sample of the alpha, in units of 16 bits */
} made;

static const made files[] = {
    {.name = "rgb", .channels = 3, .frames = 1},
    {.name = "rgba", .channels = 4, .alpha_bits = 8, .frames = 1},
    {.name = "boxes", .channels = 4, .alpha_bits = 8, .frames = 1, .container = true},
    {.name = "animation", .channels = 3, .frames = 2},
    {.name = "deep-alpha", .channels = 4, .alpha_bits = 16, .frames = 1, .added = 1},
    {.name = "deep-alpha-of-bytes", .channels = 4, .alpha_bits = 16, .frames = 1},
    {.name = "15-bit-alpha", .channels = 4, .alpha_bits = 15, .frames = 1},
    {.name = "premultiplied", .channels = 4, .alpha_bits = 8, .frames = 1, .premultiplied = true},
    {.name = "depth-channel", .channels = 4, .alpha_bits = 8, .frames = 1, .extra = JXL_CHANNEL_DEPTH},
};

static uint8_t colour_at(uint32_t pixel, uint32_t channel) {
    return (uint8_t)(pixel * 5 + channel * 70 + pixel / WIDTH * 11);
}

static uint8_t alpha_at(uint32_t pixel) {
    return (uint8_t)(pixel % WIDTH * 8);
}

static bool describe(JxlEncoder *encoder, const made *m) {
    JxlBasicInfo info;
    JxlColorEncoding srgb;
    JxlEncoderInitBasicInfo(&info);
    JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);
    info.xsize = WIDTH;
    info.ysize = HEIGHT;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    info.num_extra_channels = m->channels - 3;
    if (m->extra == JXL_CHANNEL_ALPHA) {
        info.alpha_bits = m->alpha_bits;
        info.alpha_premultiplied = m->premultiplied;
    }
    if (m->frames > 1) {
        info.have_animation = JXL_TRUE;
        info.animation.tps_numerator = 10;
        info.animation.tps_denominator = 1;
    }
    if (JxlEncoderUseContainer(encoder, m->container) != JXL_ENC_SUCCESS ||
        JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS ||
        JxlEncoderSetColorEncoding(encoder, &srgb) != JXL_ENC_SUCCESS) {
        return false;
    }
    if (m->channels == 3) {
        return true;
    }
    JxlExtraChannelInfo extra;
    JxlEncoderInitExtraChannelInfo(m->extra, &extra);
    extra.bits_per_sample = m->alpha_bits;
    extra.alpha_premultiplied = m->premultiplied;
    return JxlEncoderSetExtraChannelInfo(encoder, 0, &extra) == JXL_ENC_SUCCESS;
}

static bool add_frame(JxlEncoder *encoder, const made *m, uint32_t frame) {
    uint8_t colours[COUNT * 3];
    uint16_t alpha[COUNT];
    JxlFrameHeader header;
    JxlPixelFormat bytes = {.num_channels = 3, .data_type = JXL_TYPE_UINT8};
    JxlPixelFormat words = {.num_channels = 1, .data_type = JXL_TYPE_UINT16};
    for (uint32_t i = 0; i < COUNT; ++i) {
        for (uint32_t c = 0; c < 3; ++c) {
            colours[i * 3 + c] = (uint8_t)(colour_at(i, c) + frame);
        }
        alpha[i] = (uint16_t)(alpha_at(i) * 257U);
    }
    alpha[0] = (uint16_t)(alpha[0] + m->added);
    JxlEncoderFrameSettings *settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
    JxlEncoderInitFrameHeader(&header);
    header.duration = 1;
    return JxlEncoderSetFrameLossless(settings, JXL_TRUE) == JXL_ENC_SUCCESS &&
           (m->frames == 1 || JxlEncoderSetFrameHeader(settings, &header) == JXL_ENC_SUCCESS) &&
           JxlEncoderAddImageFrame(settings, &bytes, colours, sizeof colours) == JXL_ENC_SUCCESS &&
           (m->channels == 3 ||
            JxlEncoderSetExtraChannelBuffer(settings, &words, alpha, sizeof alpha, 0) == JXL_ENC_SUCCESS);
}

static bool save(const char *directory, const char *name, const char *ending, const void *data, size_t size) {
    char path[4096];
    int length = snprintf(path, sizeof path, "%s/%s.%s", directory, name, ending);
    FILE *file = length > 0 && (size_t)length < sizeof path ? fopen(path, "wb") : NULL;
    if (file == NULL) {
        return false;
    }
    bool ok = fwrite(data, 1, size, file) == size;
    return fclose(file) == 0 && ok;
}

static bool save_raw(const char *directory, const made *m) {
    uint8_t raw[16 + COUNT * 4] = {'T', 'P', 'I', 'C', WIDTH, 0, 0, 0, HEIGHT, 0, 0, 0, (uint8_t)m->channels};
    uint8_t *to = raw + 16;
    for (uint32_t i = 0; i < COUNT; ++i, to += m->channels) {
        for (uint32_t c = 0; c < 3; ++c) {
            to[c] = colour_at(i, c);
        }
        if (m->channels == 4) {
            to[3] = alpha_at(i);
        }
    }
    return save(directory, m->name, "raw", raw, (size_t)(to - raw));
}

static bool make(const char *directory, const made *m) {
    static uint8_t data[CAPACITY];
    uint8_t *next = data;
    size_t room = sizeof data;
    JxlEncoder *encoder = JxlEncoderCreate(NULL);
    bool ok = encoder != NULL && describe(encoder, m);
    for (uint32_t frame = 0; ok && frame < m->frames; ++frame) {
        ok = add_frame(encoder, m, frame);
    }
    if (ok) {
        JxlEncoderCloseInput(encoder);
        ok = JxlEncoderProcessOutput(encoder, &next, &room) == JXL_ENC_SUCCESS;
    }
    JxlEncoderDestroy(encoder);
    return ok && save(directory, m->name, "jxl", data, sizeof data - room) && save_raw(directory, m);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: make_files directory\n");
        return 2;
    }
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        if (!make(argv[1], &files[i])) {
            fprintf(stderr, "make_files: cannot make %s\n", files[i].name);
            return 1;
        }
    }
    return 0;
}
