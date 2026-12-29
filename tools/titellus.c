/*
 * Turns PNG pictures into JPEG XL files and back, many of them into a recording too. libpng is for this tool alone; the
 * library does not need it.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "out_file.h"
#include "png_file.h"
#include "recording.h"
#include "titellus.h"

enum {
    USAGE = 2,
};

typedef struct buffer {
    uint8_t *data;
    size_t size;
} buffer;

typedef struct arguments {
    const char *command;
    const char *from;
    const char *to;
    titellus_options options;
    titellus_rectangle part; /* without a width for all of the picture */
    bool any_colours; /* take them for sRGB whatever the file says */
    const char *const *names; /* of all files, the last of which is to */
    int name_count;
    uint32_t ticks_per_second;
} arguments;

static int complain(const char *what, const char *why) {
    (void)fprintf(stderr, "titellus: %s: %s\n", what, why);
    return 1;
}

static int print_usage(FILE *to) {
    (void)fputs("usage: titellus write [-s] [-j threads] picture.png file.jxl\n"
                "       titellus read [-s] [-j threads] [-r left,top,width,height] file.jxl picture.png\n"
                "       titellus info file.jxl\n"
                "       titellus record [-s] [-j threads] [-f ticks a second] picture.png... file.jxl\n"
                "       titellus record [-s] [-j threads] [-f ticks a second] folder file.jxl\n"
                "       titellus play [-s] [-j threads] file.jxl folder\n"
                "-s takes colours for sRGB, whatever the file says about them\n"
                "a picture whose name ends in -5.png is recorded for 5 ticks, others for one; 60 are a second\n"
                "- in the place of a file is the standard input or output; behind -- all are names of files\n",
                to);
    return USAGE;
}

static bool load_file(const char *path, buffer *out) {
    FILE *f = (strcmp(path, "-") == 0) ? stdin : fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    size_t capacity = 1U << 16U;
    bool ok = true;
    do {
        uint8_t *grown = realloc(out->data, capacity);
        ok = grown != NULL;
        if (ok) {
            out->data = grown;
            out->size += fread(out->data + out->size, 1, capacity - out->size, f);
        }
    } while (ok && out->size == capacity && (capacity *= 2U) != 0U);
    ok = ok && ferror(f) == 0;
    return fclose(f) == 0 && ok;
}

static bool save_file(const char *path, const uint8_t *data, size_t size) {
    out_file out;
    return open_out(path, &out) && close_out(&out, fwrite(data, 1, size, out.stream) == size);
}

static int write_jxl(const arguments *a) {
    png_picture png = {0};
    buffer file = {0};
    int result = 0;
    const char *error = load_png(a->from, a->any_colours, &png);
    if (error != NULL) {
        result = complain(a->from, error);
    } else {
        const titellus_status status = titellus_write(&png.picture, &a->options, &file.data, &file.size);
        if (status == TITELLUS_BAD_ARGUMENT && png.picture.colour != NULL) {
            result = complain(a->from, "has colours that cannot be kept; -s takes them for sRGB");
        } else if (status != TITELLUS_OK) {
            result = complain(a->from, titellus_status_text(status));
        } else if (!save_file(a->to, file.data, file.size)) {
            result = complain(a->to, "cannot be written");
        }
    }
    titellus_free(file.data);
    close_png(&png);
    return result;
}

/* Reads the part that was asked for, or everything. */
static titellus_status read_pixels(const arguments *a, const buffer *file, titellus_rectangle part,
                                   titellus_layout layout, uint8_t *pixels, size_t stride) {
    if (a->part.width == 0U) {
        return titellus_read(file->data, file->size, &a->options, layout, pixels, stride);
    }
    titellus_reader *reader = NULL;
    titellus_status status = titellus_reader_open(file->data, file->size, &a->options, &reader);
    if (status == TITELLUS_OK) {
        status = titellus_reader_read(reader, part, layout, pixels, stride);
    }
    titellus_reader_close(reader);
    return status;
}

/* Asks the file for its colours. Returns null, or what a PNG cannot say of them. */
static const char *find_colours(const buffer *file, const titellus_info *info, png_picture *out) {
    if (!info->has_other_colours) {
        return NULL;
    }
    out->picture.colour = &out->colour;
    out->colour = (titellus_colour){.primaries = info->primaries, .transfer = info->transfer};
    if (!info->has_profile) {
        return (info->primaries != 2U && info->transfer != 2U)
                   ? NULL
                   : "has colours that a PNG has no numbers for; -s takes them for sRGB";
    }
    const titellus_status status =
        titellus_read_profile(file->data, file->size, &out->profile, &out->colour.profile_size);
    out->colour.profile = out->profile;
    return (status == TITELLUS_OK) ? NULL : titellus_status_text(status);
}

static int read_jxl(const arguments *a, const buffer *file, const titellus_info *info) {
    static const titellus_layout layouts[2][2][2] = {
        {{TITELLUS_RGB, TITELLUS_RGBA}, {TITELLUS_RGB16, TITELLUS_RGBA16}},
        {{TITELLUS_GREY, TITELLUS_GREY_ALPHA}, {TITELLUS_GREY16, TITELLUS_GREY_ALPHA16}},
    };
    const titellus_rectangle all = {.width = info->width, .height = info->height};
    const titellus_rectangle part = (a->part.width != 0U) ? a->part : all;
    if (part.left > info->width || part.width > info->width - part.left || part.top > info->height ||
        part.height > info->height - part.top) {
        return complain(a->from, "does not reach that far");
    }
    if (!info->can_read) {
        return complain(a->from, titellus_status_text(TITELLUS_UNSUPPORTED));
    }
    if (info->is_multiplied) {
        return complain(a->from, "has alpha multiplied into its colours, which a PNG cannot have");
    }
    const bool is_deep = info->bits > 8U;
    const size_t bytes = ((info->is_grey ? 1U : 3U) + (info->has_alpha ? 1U : 0U)) * (is_deep ? 2U : 1U);
    png_picture png = {
        .picture = {.stride = part.width * bytes,
                    .width = part.width,
                    .height = part.height,
                    .layout = layouts[info->is_grey ? 1 : 0][is_deep ? 1 : 0][info->has_alpha ? 1 : 0],
                    .bits = is_deep ? info->bits : 0U},
    };
    const char *error = a->any_colours ? NULL : find_colours(file, info, &png);
    if (error == NULL) {
        const size_t stride = png.picture.stride;
        png.pixels = (part.height <= SIZE_MAX / stride) ? malloc(stride * part.height) : NULL;
        png.picture.pixels = png.pixels;
        error = (png.pixels == NULL) ? "is too large" : NULL;
    }
    if (error == NULL) {
        const titellus_status status = read_pixels(a, file, part, png.picture.layout, png.pixels, png.picture.stride);
        error = (status == TITELLUS_OK) ? NULL : titellus_status_text(status);
    }
    int result = 0;
    if (error != NULL) {
        result = complain(a->from, error);
    } else {
        error = save_png(a->to, &png.picture);
        result = (error != NULL) ? complain(a->to, error) : 0;
    }
    close_png(&png);
    return result;
}

static recording_job job_of(const arguments *a) {
    return (recording_job){
        .from = a->names,
        .count = a->name_count - 1,
        .to = a->to,
        .options = a->options,
        .ticks_per_second = a->ticks_per_second,
        .any_colours = a->any_colours,
    };
}

/* Says what is known of a recording. False if it is none that can be played. */
static bool print_recording(const buffer *file) {
    titellus_player *player = NULL;
    if (titellus_player_open(file->data, file->size, NULL, TITELLUS_RGB, &player) != TITELLUS_OK) {
        return false;
    }
    const titellus_recording_info info = titellus_player_info(player);
    titellus_player_close(player);
    (void)printf("%ux%u, recording, %u ticks in %u s\n", info.width, info.height, info.ticks, info.seconds);
    return true;
}

static int print_info(const titellus_info *info) {
    const char *alpha = info->is_multiplied ? ", alpha multiplied into the colours" : info->has_alpha ? ", alpha" : "";
    (void)printf("%ux%u%s%s", info->width, info->height, info->is_grey ? ", grey" : "", alpha);
    if (info->bits > 8U) {
        (void)printf(", %u bits", info->bits);
    }
    if (info->has_profile) {
        (void)printf(", a colour profile");
    } else if (info->has_other_colours) {
        (void)printf(", other colours than sRGB");
    }
    if (!info->has_profile && info->has_other_colours && info->primaries != 2U && info->transfer != 2U) {
        (void)printf(" (primaries %u, transfer %u)", info->primaries, info->transfer);
    }
    (void)printf("%s\n", info->can_read ? "" : ", not supported");
    return (fflush(stdout) == 0 && ferror(stdout) == 0) ? 0 : complain("standard output", "cannot be written");
}

static int use_jxl(const arguments *a) {
    buffer file = {0};
    titellus_info info;
    int result = 0;
    if (!load_file(a->from, &file)) {
        result = complain(a->from, "cannot be read");
    } else {
        const titellus_status status = titellus_read_info(file.data, file.size, &info);
        if (status != TITELLUS_OK) {
            result = complain(a->from, titellus_status_text(status));
        } else if (strcmp(a->command, "info") == 0) {
            const bool is_recording = !info.can_read && print_recording(&file);
            result = is_recording ? ((fflush(stdout) == 0) ? 0 : complain("standard output", "cannot be written"))
                                  : print_info(&info);
        } else if (strcmp(a->command, "play") == 0) {
            const recording_job job = job_of(a);
            result = play_pictures(&job, file.data, file.size);
        } else {
            result = read_jxl(a, &file, &info);
        }
    }
    free(file.data);
    return result;
}

/* A number up to this character, which may be the end; moves on behind it, but not beyond the end. */
static bool parse_number(const char **text, char stop, uint32_t *value) {
    char *end = NULL;
    if (**text < '0' || **text > '9') {
        return false;
    }
    const unsigned long long v = strtoull(*text, &end, 10);
    *value = (uint32_t)v;
    *text = (*end != '\0') ? end + 1 : end;
    return v <= UINT32_MAX && *end == stop;
}

static bool parse(int argc, char **argv, arguments *a) {
    if (argc < 2) {
        return false;
    }
    a->command = argv[1];
    const bool is_info = strcmp(a->command, "info") == 0;
    int i = 2;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        const char *option = argv[i++];
        if (strcmp(option, "--") == 0) {
            break;
        }
        if (is_info) {
            return false;
        }
        if (strcmp(option, "-s") == 0) {
            a->any_colours = true;
            continue;
        }
        const char *value = (i < argc) ? argv[i++] : "";
        const bool is_part = strcmp(option, "-r") == 0 && strcmp(a->command, "read") == 0;
        const bool is_rate = strcmp(option, "-f") == 0 && strcmp(a->command, "record") == 0;
        const bool ok =
            is_rate   ? parse_number(&value, '\0', &a->ticks_per_second) && a->ticks_per_second > 0U
            : is_part ? parse_number(&value, ',', &a->part.left) && parse_number(&value, ',', &a->part.top) &&
                            parse_number(&value, ',', &a->part.width) && parse_number(&value, '\0', &a->part.height) &&
                            a->part.width > 0U && a->part.height > 0U
                      : strcmp(option, "-j") == 0 && parse_number(&value, '\0', &a->options.threads);
        if (!ok) {
            return false;
        }
    }
    const bool is_record = strcmp(a->command, "record") == 0;
    a->names = (const char *const *)argv + i;
    a->name_count = argc - i;
    if (is_record ? a->name_count < 2 : a->name_count != (is_info ? 1 : 2)) {
        return false;
    }
    a->from = argv[i];
    a->to = is_info ? NULL : argv[argc - 1];
    return is_info || is_record || strcmp(a->command, "write") == 0 || strcmp(a->command, "read") == 0 ||
           strcmp(a->command, "play") == 0;
}

int main(int argc, char **argv) {
    arguments a = {.ticks_per_second = 60U};
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        (void)print_usage(stdout);
        return 0;
    }
    if (!parse(argc, argv, &a)) {
        return print_usage(stderr);
    }
    if (strcmp(a.command, "record") == 0) {
        const recording_job job = job_of(&a);
        return record_pictures(&job);
    }
    return (strcmp(a.command, "write") == 0) ? write_jxl(&a) : use_jxl(&a);
}
