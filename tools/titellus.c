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
    PIXELS_AT_ONCE = 1 << 24, /* about, that a picture is read by */
    LEAST_ROWS = 256,
    USUAL_RATE = 60, /* ticks a second */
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
    uint32_t ticks_per_second; /* 0 if none were asked for */
    uint32_t width; /* of raw frames, or 0 */
    uint32_t height;
    titellus_layout layout; /* of raw frames */
    bool is_raw;
    bool is_timed;
} arguments;

/* What raw frames are called by the programs on the other side of a pipe. */
static const struct {
    const char *name;
    titellus_layout layout;
} raw_formats[] = {
    {"bgr0", TITELLUS_BGRX},
    {"rgb0", TITELLUS_RGBX},
    {"bgr24", TITELLUS_BGR},
    {"rgb24", TITELLUS_RGB},
};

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
                "       titellus record [-j threads] [-f frames a second] [-p format] -v widthxheight - file.jxl\n"
                "       titellus play [-s] [-j threads] file.jxl folder\n"
                "       titellus play [-s] [-t] [-j threads] [-f frames a second] [-p format] file.jxl -\n"
                "-s takes colours for sRGB, whatever the file says about them\n"
                "a picture whose name ends in -5.png is recorded for 5 ticks, others for one; 60 are a second\n"
                "-v and -p say that raw frames come in or go out, as bgr0 (which is usual), rgb0, bgr24 or rgb24\n"
                "-t plays raw frames when they are due, instead of as fast as they are taken\n"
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

static bool write_file(void *context, const uint8_t *data, size_t size) {
    return fwrite(data, 1, size, context) == size;
}

static int write_jxl(const arguments *a) {
    png_source *source = NULL;
    titellus_rows rows;
    const char *error = open_png(a->from, a->any_colours, &source, &rows);
    if (error != NULL) {
        return complain(a->from, error);
    }
    out_file out;
    if (!open_out(a->to, &out)) {
        (void)close_png(source);
        return complain(a->to, "cannot be written");
    }
    const titellus_sink sink = {.write = write_file, .context = out.stream};
    const titellus_status status = titellus_write_rows(&rows, &a->options, &sink);
    const bool is_odd = status == TITELLUS_BAD_ARGUMENT && rows.colour != NULL;
    const bool saved = close_out(&out, status == TITELLUS_OK);
    error = close_png(source);
    if (is_odd) {
        return complain(a->from, "has colours that cannot be kept; -s takes them for sRGB");
    }
    if (status != TITELLUS_OK && status != TITELLUS_SINK_FAILED) {
        return complain(a->from, (error != NULL) ? error : titellus_status_text(status));
    }
    return saved ? 0 : complain(a->to, "cannot be written");
}

/* A part of a picture whose rows are read as they are asked for. */
typedef struct part_reader {
    const arguments *a;
    const buffer *file;
    titellus_rectangle part;
    bool is_all; /* of the picture */
    titellus_layout layout;
    titellus_reader *reader; /* or null as long as none was needed */
    titellus_status status;
} part_reader;

static bool read_part(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    part_reader *r = context;
    const titellus_options *options = &r->a->options;
    if (r->is_all && rows == r->part.height) {
        r->status = titellus_read(r->file->data, r->file->size, options, r->layout, pixels, stride);
        return r->status == TITELLUS_OK;
    }
    if (r->reader == NULL) {
        r->status = titellus_reader_open(r->file->data, r->file->size, options, &r->reader);
    }
    if (r->status == TITELLUS_OK) {
        const titellus_rectangle wanted = {
            .left = r->part.left, .top = r->part.top + first_row, .width = r->part.width, .height = rows};
        r->status = titellus_reader_read(r->reader, wanted, r->layout, pixels, stride);
    }
    return r->status == TITELLUS_OK;
}

/* Asks the file for its colours, with a profile to be freed. Returns null, or what a PNG cannot say of them. */
static const char *find_colours(const buffer *file, const titellus_info *info, titellus_colour *out,
                                uint8_t **profile) {
    if (!info->has_other_colours) {
        return NULL;
    }
    *out = (titellus_colour){.primaries = info->primaries, .transfer = info->transfer};
    if (!info->has_profile) {
        return (info->primaries != 2U && info->transfer != 2U)
                   ? NULL
                   : "has colours that a PNG has no numbers for; -s takes them for sRGB";
    }
    const titellus_status status = titellus_read_profile(file->data, file->size, profile, &out->profile_size);
    out->profile = *profile;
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
    titellus_colour colour = {0};
    uint8_t *profile = NULL;
    const char *error = a->any_colours ? NULL : find_colours(file, info, &colour, &profile);
    if (error != NULL) {
        return complain(a->from, error);
    }
    const bool is_deep = info->bits > 8U;
    part_reader r = {
        .a = a,
        .file = file,
        .part = part,
        .is_all = a->part.width == 0U,
        .layout = layouts[info->is_grey ? 1 : 0][is_deep ? 1 : 0][info->has_alpha ? 1 : 0],
    };
    const titellus_rows rows = {
        .read = read_part,
        .context = &r,
        .width = part.width,
        .height = part.height,
        .layout = r.layout,
        .bits = is_deep ? info->bits : 0U,
        .colour = (info->has_other_colours && !a->any_colours) ? &colour : NULL,
    };
    const uint32_t most = PIXELS_AT_ONCE / part.width;
    error = save_png(a->to, &rows, (most > LEAST_ROWS) ? most : LEAST_ROWS);
    titellus_reader_close(r.reader);
    titellus_free(profile);
    if (r.status != TITELLUS_OK) {
        return complain(a->from, titellus_status_text(r.status));
    }
    return (error != NULL) ? complain(a->to, error) : 0;
}

static recording_job job_of(const arguments *a) {
    return (recording_job){
        .from = a->names,
        .count = a->name_count - 1,
        .to = a->to,
        .options = a->options,
        .ticks_per_second = a->ticks_per_second,
        .any_colours = a->any_colours,
        .width = a->width,
        .height = a->height,
        .layout = a->layout,
        .is_timed = a->is_timed,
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
            result = a->is_raw ? play_raw(&job, file.data, file.size) : play_pictures(&job, file.data, file.size);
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

static bool parse_format(const char *value, arguments *a) {
    for (size_t i = 0; i < sizeof raw_formats / sizeof *raw_formats; ++i) {
        if (strcmp(value, raw_formats[i].name) == 0) {
            a->layout = raw_formats[i].layout;
            a->is_raw = true;
            return true;
        }
    }
    return false;
}

/* Reads an option that has a value. False if the command does not know it. */
static bool parse_option(const char *option, const char *value, arguments *a) {
    const bool is_record = strcmp(a->command, "record") == 0;
    const bool is_play = strcmp(a->command, "play") == 0;
    if (option[1] == '\0' || option[2] != '\0') {
        return false;
    }
    switch (option[1]) {
    case 'j':
        return parse_number(&value, '\0', &a->options.threads);
    case 'f':
        return (is_record || is_play) && parse_number(&value, '\0', &a->ticks_per_second) && a->ticks_per_second > 0U;
    case 'p':
        return (is_record || is_play) && parse_format(value, a);
    case 'r':
        return strcmp(a->command, "read") == 0 && parse_number(&value, ',', &a->part.left) &&
               parse_number(&value, ',', &a->part.top) && parse_number(&value, ',', &a->part.width) &&
               parse_number(&value, '\0', &a->part.height) && a->part.width > 0U && a->part.height > 0U;
    case 'v':
        a->is_raw = true;
        return is_record && parse_number(&value, 'x', &a->width) && parse_number(&value, '\0', &a->height) &&
               a->width > 0U && a->height > 0U;
    default:
        return false;
    }
}

static bool parse(int argc, char **argv, arguments *a) {
    if (argc < 2) {
        return false;
    }
    a->command = argv[1];
    const bool is_info = strcmp(a->command, "info") == 0;
    const bool is_record = strcmp(a->command, "record") == 0;
    const bool is_play = strcmp(a->command, "play") == 0;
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
        } else if (strcmp(option, "-t") == 0 && is_play) {
            a->is_timed = true;
        } else if (!parse_option(option, (i < argc) ? argv[i++] : "", a)) {
            return false;
        }
    }
    a->names = (const char *const *)argv + i;
    a->name_count = argc - i;
    if ((is_record && !a->is_raw) ? a->name_count < 2 : a->name_count != (is_info ? 1 : 2)) {
        return false;
    }
    a->from = argv[i];
    a->to = is_info ? NULL : argv[argc - 1];
    a->is_raw = a->is_raw || (is_play && strcmp(a->to, "-") == 0);
    if ((is_record && a->is_raw && a->width == 0U) ||
        (is_play && !a->is_raw && (a->is_timed || a->ticks_per_second != 0U))) {
        return false; /* what only raw frames have, or have to have */
    }
    if (is_record && a->ticks_per_second == 0U) {
        a->ticks_per_second = USUAL_RATE;
    }
    return is_info || is_record || is_play || strcmp(a->command, "write") == 0 || strcmp(a->command, "read") == 0;
}

int main(int argc, char **argv) {
    arguments a = {.layout = TITELLUS_BGRX};
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        (void)print_usage(stdout);
        return 0;
    }
    if (!parse(argc, argv, &a)) {
        return print_usage(stderr);
    }
    if (strcmp(a.command, "record") == 0) {
        const recording_job job = job_of(&a);
        return a.is_raw ? record_raw(&job) : record_pictures(&job);
    }
    return (strcmp(a.command, "write") == 0) ? write_jxl(&a) : use_jxl(&a);
}
