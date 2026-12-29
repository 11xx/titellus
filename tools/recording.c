#define _XOPEN_SOURCE 700

#include "recording.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <dirent.h>
#include <sys/stat.h>

#include "out_file.h"
#include "png_file.h"

enum {
    PATH_ROOM = 4096,
    ROWS_AT_ONCE = 64,
    NANOSECONDS = 1000000000, /* in one second */
};

static int complain(const char *what, const char *why) {
    (void)fprintf(stderr, "titellus: %s: %s\n", what, why);
    return 1;
}

typedef struct name_list {
    char **items;
    size_t count;
} name_list;

static void free_names(name_list *names) {
    for (size_t i = 0; i < names->count; ++i) {
        free(names->items[i]);
    }
    free(names->items);
    *names = (name_list){0};
}

/* Takes over the name, which is null when memory ran out. */
static bool add_name(name_list *names, char *name) {
    char **grown = (name != NULL) ? realloc(names->items, (names->count + 1U) * sizeof *grown) : NULL;
    if (grown == NULL) {
        free(name);
        return false;
    }
    names->items = grown;
    grown[names->count++] = name;
    return true;
}

static int compare_names(const void *a, const void *b) {
    const char *const *x = a;
    const char *const *y = b;
    return strcmp(*x, *y);
}

static char *join_path(const char *folder, const char *name) {
    const size_t size = strlen(folder) + strlen(name) + 2U;
    char *path = malloc(size);
    if (path != NULL) {
        (void)snprintf(path, size, "%s/%s", folder, name);
    }
    return path;
}

/* The PNG pictures in a folder by their names. */
static bool list_folder(const char *folder, name_list *names) {
    DIR *d = opendir(folder);
    bool ok = d != NULL;
    for (const struct dirent *e = ok ? readdir(d) : NULL; ok && e != NULL; e = readdir(d)) {
        const size_t length = strlen(e->d_name);
        if (length > 4U && strcmp(e->d_name + length - 4U, ".png") == 0) {
            ok = add_name(names, join_path(folder, e->d_name));
        }
    }
    if (d != NULL) {
        (void)closedir(d);
    }
    if (ok && names->count > 0U) {
        qsort(names->items, names->count, sizeof *names->items, compare_names);
    }
    return ok;
}

/* The number between the last hyphen of a name and its end in .png, or 1. */
static uint32_t ticks_of(const char *path) {
    const char *hyphen = strrchr(path, '-');
    if (hyphen == NULL || hyphen[1] < '0' || hyphen[1] > '9') {
        return 1U;
    }
    char *end = NULL;
    const unsigned long long ticks = strtoull(hyphen + 1, &end, 10);
    return (strcmp(end, ".png") == 0 && ticks > 0U && ticks <= UINT32_MAX) ? (uint32_t)ticks : 1U;
}

static bool put(void *context, const uint8_t *data, size_t size) {
    return fwrite(data, 1, size, context) == size;
}

/*
 * A recorder has one layout, while pictures come with and without colours and alpha: all are packed as RGB.
 * False if one can be seen through.
 */
static bool pack_rgb(const titellus_picture *p, uint8_t *pixels) {
    const bool is_grey = p->layout == TITELLUS_GREY || p->layout == TITELLUS_GREY_ALPHA;
    const bool has_alpha = p->layout == TITELLUS_RGBA || p->layout == TITELLUS_GREY_ALPHA;
    const size_t colours = is_grey ? 1U : 3U;
    const size_t step = colours + (has_alpha ? 1U : 0U);
    for (uint32_t y = 0; y < p->height; ++y) {
        const uint8_t *from = p->pixels + y * p->stride;
        uint8_t *to = pixels + (size_t)y * p->width * 3U;
        for (uint32_t x = 0; x < p->width; ++x, from += step, to += 3) {
            if (has_alpha && from[colours] != UINT8_MAX) {
                return false;
            }
            const uint8_t rgb[3] = {from[0], from[is_grey ? 0 : 1], from[is_grey ? 0 : 2]};
            memcpy(to, rgb, sizeof rgb);
        }
    }
    return true;
}

/* Why a picture cannot be a frame, or null. */
static const char *find_obstacle(const titellus_picture *p) {
    if (p->layout >= TITELLUS_RGB16) {
        return "has more than 8 bits a channel, which recordings do not keep";
    }
    return (p->colour != NULL) ? "has other colours than sRGB, which recordings do not keep; -s takes them for sRGB"
                               : NULL;
}

/* The recording gets the size of the first picture. Null, or what went wrong. */
static const char *add_frame(const recording_job *job, const titellus_picture *picture, uint32_t ticks, FILE *out,
                             titellus_recording *recording, titellus_recorder **recorder) {
    if (*recorder != NULL && (picture->width != recording->width || picture->height != recording->height)) {
        return "has another size than the first picture";
    }
    const size_t stride = (size_t)picture->width * 3U;
    uint8_t *pixels = malloc(stride * picture->height); /* at most three times what is in memory already */
    if (pixels == NULL) {
        return "needs more memory than there is";
    }
    titellus_status status = TITELLUS_OK;
    const bool is_opaque = pack_rgb(picture, pixels);
    if (is_opaque && *recorder == NULL) {
        const titellus_sink sink = {.write = put, .context = out};
        recording->width = picture->width;
        recording->height = picture->height;
        status = titellus_recorder_open(recording, &job->options, &sink, recorder);
    }
    if (is_opaque && status == TITELLUS_OK) {
        status = titellus_recorder_add(*recorder, pixels, stride, ticks);
    }
    free(pixels);
    if (!is_opaque) {
        return "is not opaque, as frames of a recording have to be";
    }
    return (status != TITELLUS_OK) ? titellus_status_text(status) : NULL;
}

static const char *add_picture(const recording_job *job, const char *path, FILE *out, titellus_recording *recording,
                               titellus_recorder **recorder) {
    enum { MOST_BYTES = 4 }; /* of a pixel, as others are refused before they are read */
    png_source *source = NULL;
    titellus_rows rows;
    const char *error = open_png(path, job->any_colours, &source, &rows);
    if (error != NULL) {
        return error;
    }
    titellus_picture picture = {
        .width = rows.width,
        .height = rows.height,
        .stride = (size_t)rows.width * MOST_BYTES,
        .layout = rows.layout,
        .colour = rows.colour,
    };
    error = find_obstacle(&picture);
    uint8_t *pixels = NULL;
    if (error == NULL) {
        pixels = (rows.height <= SIZE_MAX / picture.stride) ? malloc(picture.stride * rows.height) : NULL;
        error = (pixels == NULL) ? "is too large" : NULL;
    }
    if (error == NULL && rows.read(rows.context, 0U, rows.height, pixels, picture.stride)) {
        picture.pixels = pixels;
        error = add_frame(job, &picture, ticks_of(path), out, recording, recorder);
    }
    free(pixels);
    const char *trouble = close_png(source);
    return (error != NULL) ? error : trouble;
}

int record_pictures(const recording_job *job) {
    name_list names = {0};
    struct stat what;
    const char *const *paths = job->from;
    size_t count = (size_t)job->count;
    if (count == 1U && stat(paths[0], &what) == 0 && S_ISDIR(what.st_mode)) {
        if (!list_folder(paths[0], &names) || names.count == 0U) {
            free_names(&names);
            return complain(paths[0], "holds no PNG pictures that could be listed");
        }
        paths = (const char *const *)names.items;
        count = names.count;
    }
    out_file out;
    if (!open_out(job->to, &out)) {
        free_names(&names);
        return complain(job->to, "cannot be written");
    }
    titellus_recording recording = {.layout = TITELLUS_RGB, .ticks_per_second = job->ticks_per_second};
    titellus_recorder *recorder = NULL;
    int result = 0;
    for (size_t i = 0; i < count && result == 0; ++i) {
        const char *error = add_picture(job, paths[i], out.stream, &recording, &recorder);
        result = (error != NULL) ? complain(paths[i], error) : 0;
    }
    if (result == 0) {
        const titellus_status status = titellus_recorder_finish(recorder);
        result = (status != TITELLUS_OK) ? complain(job->to, titellus_status_text(status)) : 0;
    }
    titellus_recorder_close(recorder);
    if (!close_out(&out, result == 0) && result == 0) {
        result = complain(job->to, "cannot be written");
    }
    free_names(&names);
    return result;
}

/* Gives the rows of a picture of RGB in memory. */
static bool read_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    const titellus_picture *picture = context;
    for (uint32_t y = 0; y < rows; ++y) {
        memcpy(pixels + y * stride, picture->pixels + (first_row + y) * picture->stride, (size_t)picture->width * 3U);
    }
    return true;
}

int play_pictures(const recording_job *job, const uint8_t *file, size_t size) {
    titellus_player *player = NULL;
    titellus_status status = titellus_player_open(file, size, &job->options, TITELLUS_RGB, &player);
    if (status != TITELLUS_OK) {
        return complain(job->from[0], titellus_status_text(status));
    }
    const titellus_recording_info info = titellus_player_info(player);
    const size_t stride = (size_t)info.width * 3U;
    uint8_t *pixels = (info.height <= SIZE_MAX / stride) ? malloc(stride * info.height) : NULL;
    titellus_picture picture = {
        .pixels = pixels, .stride = stride, .width = info.width, .height = info.height, .layout = TITELLUS_RGB};
    const titellus_rows rows = {
        .read = read_rows, .context = &picture, .width = info.width, .height = info.height, .layout = TITELLUS_RGB};
    titellus_shown shown = {.is_end = false};
    int result = 0;
    if (info.has_other_colours && !job->any_colours) {
        result = complain(job->from[0], "names other colours than sRGB, or carries a profile; -s takes them for sRGB");
    } else if (pixels == NULL) {
        result = complain(job->from[0], "is too large");
    } else if (mkdir(job->to, 0777) != 0 && errno != EEXIST) {
        result = complain(job->to, "cannot be made");
    }
    for (uint32_t i = 1; result == 0 && !shown.is_end; ++i) {
        status = titellus_player_next(player, pixels, stride, &shown);
        if (status != TITELLUS_OK) {
            result = complain(job->from[0], titellus_status_text(status));
        } else if (!shown.is_end) {
            char path[PATH_ROOM];
            const int length = snprintf(path, sizeof path, "%s/%08u-%u.png", job->to, i, shown.ticks);
            const char *error =
                (length < 0 || length >= PATH_ROOM) ? "is too long a name" : save_png(path, &rows, ROWS_AT_ONCE);
            result = (error != NULL) ? complain(job->to, error) : 0;
        }
    }
    free(pixels);
    titellus_player_close(player);
    return result;
}

static size_t bytes_of(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

/* Memory for a raw frame, whose rows have this many bytes. Null when it is too large. */
static uint8_t *new_frame(uint32_t width, uint32_t height, titellus_layout layout, size_t *stride) {
    *stride = (size_t)width * bytes_of(layout);
    return (height <= SIZE_MAX / *stride) ? malloc(*stride * height) : NULL;
}

/* Records frames until there are no more. Returns null, or what went wrong. */
static const char *add_raw_frames(titellus_recorder *recorder, FILE *in, uint8_t *pixels, size_t stride, size_t size) {
    size_t got = fread(pixels, 1, size, in);
    titellus_status status = TITELLUS_OK;
    bool has_any = false;
    while (status == TITELLUS_OK && got == size) {
        status = titellus_recorder_add(recorder, pixels, stride, 1U);
        got = (status == TITELLUS_OK) ? fread(pixels, 1, size, in) : 0U;
        has_any = true;
    }
    if (status == TITELLUS_OK && !has_any) {
        return "holds less than one frame of this size";
    }
    status = (status == TITELLUS_OK) ? titellus_recorder_finish(recorder) : status;
    return (status != TITELLUS_OK) ? titellus_status_text(status) : NULL;
}

int record_raw(const recording_job *job) {
    size_t stride = 0;
    uint8_t *pixels = new_frame(job->width, job->height, job->layout, &stride);
    if (pixels == NULL) {
        return complain(job->from[0], "has frames that are too large");
    }
    const bool is_input = strcmp(job->from[0], "-") == 0;
    FILE *in = is_input ? stdin : fopen(job->from[0], "rb");
    out_file out;
    if (in == NULL || !open_out(job->to, &out)) {
        const int result = complain((in == NULL) ? job->from[0] : job->to, strerror(errno));
        free(pixels);
        if (in != NULL) {
            (void)fclose(in);
        }
        return result;
    }
    if (is_input) {
        /* Ctrl-C reaches both ends of a pipe. The other end stops at it, and what has come by then is kept. */
        (void)signal(SIGINT, SIG_IGN);
    }
    const titellus_recording recording = {
        .width = job->width,
        .height = job->height,
        .layout = job->layout,
        .ticks_per_second = job->ticks_per_second,
    };
    const titellus_sink sink = {.write = put, .context = out.stream};
    titellus_recorder *recorder = NULL;
    const titellus_status status = titellus_recorder_open(&recording, &job->options, &sink, &recorder);
    const char *error = (status != TITELLUS_OK) ? titellus_status_text(status)
                                                : add_raw_frames(recorder, in, pixels, stride, stride * job->height);
    titellus_recorder_close(recorder);
    int result = (error != NULL) ? complain(job->from[0], error) : 0;
    if (!close_out(&out, result == 0) && result == 0) {
        result = complain(job->to, "cannot be written");
    }
    if (fclose(in) != 0 && result == 0) {
        result = complain(job->from[0], "cannot be read");
    }
    free(pixels);
    return result;
}

/* Sleeps until a frame is due. */
static void wait_for(const struct timespec *start, uint64_t frame, const titellus_recording_info *rate) {
    const uint64_t second = frame * rate->seconds / rate->ticks;
    const uint64_t rest = frame * rate->seconds % rate->ticks * NANOSECONDS / rate->ticks;
    struct timespec due = {.tv_sec = start->tv_sec + (time_t)second, .tv_nsec = start->tv_nsec + (long)rest};
    if (due.tv_nsec >= NANOSECONDS) {
        due.tv_sec += 1;
        due.tv_nsec -= NANOSECONDS;
    }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL) == EINTR) {
    }
}

int play_raw(const recording_job *job, const uint8_t *file, size_t size) {
    titellus_player *player = NULL;
    titellus_status status = titellus_player_open(file, size, &job->options, job->layout, &player);
    if (status != TITELLUS_OK) {
        return complain(job->from[0], titellus_status_text(status));
    }
    const titellus_recording_info info = titellus_player_info(player);
    titellus_recording_info rate = info; /* of the frames that are given */
    if (job->ticks_per_second != 0U) {
        rate.ticks = job->ticks_per_second;
        rate.seconds = 1U;
    }
    size_t stride = 0;
    uint8_t *pixels = new_frame(info.width, info.height, job->layout, &stride);
    out_file out;
    int result = 0;
    if (pixels == NULL) {
        result = complain(job->from[0], "is too large");
    } else if (info.has_other_colours && !job->any_colours) {
        result = complain(job->from[0], "names other colours than sRGB, or carries a profile; -s takes them for sRGB");
    } else if (!open_out(job->to, &out)) {
        result = complain(job->to, "cannot be written");
    } else {
        struct timespec start;
        (void)clock_gettime(CLOCK_MONOTONIC, &start);
        titellus_shown shown = {.is_end = false};
        bool is_taken = true;
        for (uint64_t given = 0; is_taken && status == TITELLUS_OK && !shown.is_end;) {
            status = titellus_player_next(player, pixels, stride, &shown);
            const uint64_t end = shown.start + shown.ticks;
            while (is_taken && status == TITELLUS_OK && !shown.is_end &&
                   (double)given * rate.seconds * info.ticks < (double)end * info.seconds * rate.ticks) {
                if (job->is_timed) {
                    wait_for(&start, given, &rate);
                }
                is_taken = put(out.stream, pixels, stride * info.height) && fflush(out.stream) == 0;
                given += 1U;
            }
        }
        result = (status != TITELLUS_OK) ? complain(job->from[0], titellus_status_text(status)) : 0;
        if (!close_out(&out, result == 0 && is_taken) && result == 0) {
            result = complain(job->to, "cannot be written");
        }
    }
    free(pixels);
    titellus_player_close(player);
    return result;
}
