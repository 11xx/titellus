#include <jxl/decode.h>
#include <jxl/thread_parallel_runner.h>
#include <jxl/version.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../boxes.h"
#include "../raw.h"

typedef struct pair {
    const char *file;
    const char *raw;
} pair;

typedef struct options {
    uint32_t runs;
    uint32_t threads;
    pair *pairs;
    size_t count;
} options;

typedef struct decoded {
    uint8_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
} decoded;

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static bool fail(char *why, const char *text) {
    snprintf(why, BENCH_WHY_SIZE, "%s", text);
    return false;
}

/* The comparison is made with 8 bits, where a deeper sample can look right without being so. */
static bool check_depths(JxlDecoder *decoder, const JxlBasicInfo *info, char *why) {
    JxlExtraChannelInfo extra;
    if (info->bits_per_sample != 8 || info->exponent_bits_per_sample != 0) {
        return fail(why, "the file does not hold 8-bit integers");
    }
    if (info->num_extra_channels == 0) {
        return true;
    }
    if (info->num_extra_channels > 1 || JxlDecoderGetExtraChannelInfo(decoder, 0, &extra) != JXL_DEC_SUCCESS ||
        extra.type != JXL_CHANNEL_ALPHA) {
        return fail(why, "the file holds channels besides colour and alpha");
    }
    if (extra.bits_per_sample != 8 || extra.exponent_bits_per_sample != 0) {
        return fail(why, "the alpha does not hold 8-bit integers");
    }
    return !extra.alpha_premultiplied || fail(why, "the colours are multiplied by the alpha");
}

/* The samples stay in the colour space of the file: no output profile is ever asked for. */
static bool take_events(JxlDecoder *decoder, decoded *out, char *why) {
    JxlPixelFormat format = {
        .data_type = JXL_TYPE_UINT8,
        .endianness = JXL_NATIVE_ENDIAN,
    };
    for (;;) {
        switch (JxlDecoderProcessInput(decoder)) {
        case JXL_DEC_BASIC_INFO: {
            JxlBasicInfo info;
            if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS) {
                return fail(why, "libjxl: no basic information");
            }
            if (!check_depths(decoder, &info, why)) {
                return false;
            }
            out->width = info.xsize;
            out->height = info.ysize;
            out->channels = info.num_color_channels + (info.alpha_bits > 0 ? 1U : 0U);
            format.num_channels = out->channels;
            break;
        }
        case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
            size_t size = 0;
            if (out->pixels != NULL) {
                return fail(why, "the file holds more than one picture");
            }
            if (JxlDecoderImageOutBufferSize(decoder, &format, &size) != JXL_DEC_SUCCESS) {
                return fail(why, "libjxl: no size for the pixels");
            }
            out->pixels = malloc(size);
            if (out->pixels == NULL) {
                return fail(why, "not enough memory for the pixels");
            }
            if (JxlDecoderSetImageOutBuffer(decoder, &format, out->pixels, size) != JXL_DEC_SUCCESS) {
                return fail(why, "libjxl: refuses the buffer for the pixels");
            }
            break;
        }
        case JXL_DEC_FULL_IMAGE:
            break;
        case JXL_DEC_SUCCESS:
            return out->pixels != NULL || fail(why, "the file holds no picture");
        case JXL_DEC_NEED_MORE_INPUT:
            return fail(why, "libjxl: the file ends too early");
        default:
            return fail(why, "libjxl: cannot decode the file");
        }
    }
}

static bool decode(const uint8_t *data, size_t size, uint32_t threads, decoded *out, char *why) {
    *out = (decoded){0};
    JxlDecoder *decoder = JxlDecoderCreate(NULL);
    void *runner = threads > 1 ? JxlThreadParallelRunnerCreate(NULL, threads) : NULL;
    bool ok = decoder != NULL && (threads <= 1 || runner != NULL);
    if (ok && runner != NULL) {
        ok = JxlDecoderSetParallelRunner(decoder, JxlThreadParallelRunner, runner) == JXL_DEC_SUCCESS;
    }
    ok = ok && JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
         JxlDecoderSetInput(decoder, data, size) == JXL_DEC_SUCCESS;
    if (ok) {
        JxlDecoderCloseInput(decoder);
        ok = take_events(decoder, out, why);
    } else {
        fail(why, "libjxl: cannot start a decoder");
    }
    if (decoder != NULL) {
        JxlDecoderDestroy(decoder);
    }
    if (runner != NULL) {
        JxlThreadParallelRunnerDestroy(runner);
    }
    if (!ok) {
        free(out->pixels);
        *out = (decoded){0};
    }
    return ok;
}

static bool check(const bench_picture *picture, const uint8_t *data, size_t size, const options *opts, double *best,
                  char *why) {
    for (uint32_t run = 0; run < opts->runs; ++run) {
        decoded got;
        double start = now_ms();
        if (!decode(data, size, opts->threads, &got, why)) {
            return false;
        }
        double spent = now_ms() - start;
        *best = run == 0 || spent < *best ? spent : *best;
        bool same = got.width == picture->width && got.height == picture->height;
        if (same) {
            same = bench_picture_same(picture, got.pixels, got.channels, why);
        } else {
            snprintf(why, BENCH_WHY_SIZE, "the size is %u x %u and should be %u x %u", got.width, got.height,
                     picture->width, picture->height);
        }
        free(got.pixels);
        if (!same) {
            return false;
        }
    }
    return true;
}

static bool check_pair(const pair *both, const options *opts) {
    char why[BENCH_WHY_SIZE] = "";
    bench_picture picture = {0};
    uint8_t *data = NULL;
    size_t size = 0;
    double best = 0;
    bool ok = bench_picture_load(both->raw, &picture, why) && bench_file_load(both->file, &data, &size, why);
    if (ok) {
        const char *wrong = bench_boxes_check(data, size);
        ok = wrong == NULL ? check(&picture, data, size, opts, &best, why) : fail(why, wrong);
    }
    if (ok) {
        printf("OK\t%s\t%.3f ms\n", both->file, best);
    } else {
        printf("FAIL\t%s\t%s\n", both->file, why);
    }
    fflush(stdout);
    free(data);
    bench_picture_free(&picture);
    return ok;
}

static bool add_pair(options *opts, const char *file, const char *raw) {
    pair *larger = realloc(opts->pairs, (opts->count + 1) * sizeof *larger);
    if (larger == NULL) {
        return false;
    }
    opts->pairs = larger;
    opts->pairs[opts->count++] = (pair){.file = file, .raw = raw};
    return true;
}

/* Each line of a list holds the two paths with a tab between them. The pairs point into the list, which stays. */
static bool add_list(options *opts, const char *path) {
    char why[BENCH_WHY_SIZE];
    uint8_t *data = NULL;
    size_t size = 0;
    if (!bench_file_load(path, &data, &size, why)) {
        fprintf(stderr, "%s: %s\n", path, why);
        return false;
    }
    data[size] = '\0';
    char *rest = NULL;
    for (char *line = strtok_r((char *)data, "\r\n", &rest); line != NULL; line = strtok_r(NULL, "\r\n", &rest)) {
        char *tab = strchr(line, '\t');
        if (tab == NULL) {
            fprintf(stderr, "%s: a line without a tab: %s\n", path, line);
            return false;
        }
        *tab = '\0';
        if (!add_pair(opts, line, tab + 1)) {
            return false;
        }
    }
    return true;
}

static bool parse_count(const char *text, uint32_t *out) {
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (value < 1 || value > 1024 || *end != '\0') {
        return false;
    }
    *out = (uint32_t)value;
    return true;
}

static bool parse_option(options *opts, const char *name, const char *value) {
    if (value == NULL) {
        return false;
    }
    if (strcmp(name, "-n") == 0) {
        return parse_count(value, &opts->runs);
    }
    if (strcmp(name, "-t") == 0) {
        return parse_count(value, &opts->threads);
    }
    return strcmp(name, "-l") == 0 && add_list(opts, value);
}

static bool parse(int argc, char **argv, options *opts) {
    int at = 1;
    for (; at < argc && argv[at][0] == '-'; at += 2) {
        if (!parse_option(opts, argv[at], argv[at + 1])) {
            return false;
        }
    }
    if ((argc - at) % 2 != 0) {
        return false;
    }
    for (; at < argc; at += 2) {
        if (!add_pair(opts, argv[at], argv[at + 1])) {
            return false;
        }
    }
    return opts->count > 0;
}

int main(int argc, char **argv) {
    options opts = {
        .runs = 1,
        .threads = 1,
    };
    if (!parse(argc, argv, &opts)) {
        fprintf(stderr, "usage: read_libjxl [-n runs] [-t threads] [-l list]... [file.jxl picture.raw]...\n");
        return 2;
    }
    size_t failed = 0;
    for (size_t i = 0; i < opts.count; ++i) {
        failed += check_pair(&opts.pairs[i], &opts) ? 0 : 1;
    }
    uint32_t version = JxlDecoderVersion();
    fprintf(stderr, "libjxl %u.%u.%u: %zu files, %zu failed\n", version / 1000000, version / 1000 % 1000,
            version % 1000, opts.count, failed);
    return failed == 0 ? 0 : 1;
}
