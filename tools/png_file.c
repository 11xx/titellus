#include "png_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "out_file.h"

enum {
    MAX_SIDE = 1 << 30,
};

/* What has to survive the jump out of libpng when it finds an error, so the function that jumps back only points to it. */
typedef struct png_job {
    FILE *file;
    png_structp png;
    png_infop info;
    uint8_t *pixels;
    bool any_colours; /* take them for sRGB whatever the file says */
    bool lost_colours; /* a chunk about them could not be used */
    const char *trouble; /* what to say when libpng finds an error */
    const char *error;
} png_job;

static void keep_error(png_structp png, png_const_charp message) {
    png_job *job = png_get_error_ptr(png);
    (void)message; /* it does not outlast libpng's memory */
    job->error = job->trouble;
    png_longjmp(png, 1);
}

/* libpng leaves out chunks that it cannot use, with a warning that begins with their names. */
static void note_warning(png_structp png, png_const_charp message) {
    static const char *const names[] = {"cICP", "iCCP", "sRGB", "gAMA", "cHRM"};
    png_job *job = png_get_error_ptr(png);
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        job->lost_colours = job->lost_colours || strncmp(message, names[i], strlen(names[i])) == 0;
    }
}

static bool is_near(double value, double wanted) {
    const double most = 0.002;
    return value >= wanted - most && value <= wanted + most;
}

/* Whether the colours are those of sRGB, as far as the file says anything. What says it best comes first. */
static bool is_srgb(const png_job *job) {
    png_structp png = job->png;
    png_infop info = job->info;
#ifdef PNG_cICP_SUPPORTED
    png_byte primaries;
    png_byte curve;
    png_byte matrix;
    png_byte full;
    if (png_get_cICP(png, info, &primaries, &curve, &matrix, &full) != 0U) {
        return primaries == 1U && curve == 13U && full == 1U;
    }
#endif
    int intent;
    const bool says_so = png_get_sRGB(png, info, &intent) != 0U; /* also when libpng knows the profile */
    if (says_so || png_get_valid(png, info, PNG_INFO_iCCP) != 0U) {
        return says_so;
    }
    if (job->lost_colours) {
        return false;
    }
    double gamma;
    if (png_get_gAMA(png, info, &gamma) != 0U && !is_near(gamma, 1.0 / 2.2)) {
        return false;
    }
    static const double wanted[8] = {0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06};
    double p[8];
    if (png_get_cHRM(png, info, &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6], &p[7]) != 0U) {
        for (uint32_t i = 0; i < 8U; ++i) {
            if (!is_near(p[i], wanted[i])) {
                return false;
            }
        }
    }
    return true;
}

/* Reads rows as they are, but for palettes, grey and small depths, which become whole bytes of RGB. */
static void read_picture(png_job *job, titellus_picture *picture) {
    png_init_io(job->png, job->file);
    png_set_user_limits(job->png, MAX_SIDE, MAX_SIDE);
    png_set_keep_unknown_chunks(job->png, PNG_HANDLE_CHUNK_ALWAYS, (png_const_bytep) "acTL", 1);
    png_read_info(job->png, job->info);
    png_unknown_chunkp chunks;
    if (png_get_unknown_chunks(job->png, job->info, &chunks) > 0) {
        job->error = "is animated, and only still pictures can be kept";
        return;
    }
    if (!job->any_colours && !is_srgb(job)) {
        job->error = "has colours other than sRGB, or a profile that may; -s takes them for sRGB";
        return;
    }
    if (png_get_bit_depth(job->png, job->info) == 16U) {
        job->error = "has 16 bits a channel, and only 8 can be kept";
        return;
    }
    png_set_expand(job->png);
    png_set_gray_to_rgb(job->png);
    const int passes = png_set_interlace_handling(job->png);
    png_read_update_info(job->png, job->info);
    picture->width = png_get_image_width(job->png, job->info);
    picture->height = png_get_image_height(job->png, job->info);
    picture->stride = png_get_rowbytes(job->png, job->info);
    picture->layout = (png_get_channels(job->png, job->info) == 4U) ? TITELLUS_RGBA : TITELLUS_RGB;
    job->pixels = (picture->height <= SIZE_MAX / picture->stride) ? malloc(picture->stride * picture->height) : NULL;
    if (job->pixels == NULL) {
        job->error = "is too large";
        return;
    }
    for (int pass = 0; pass < passes; ++pass) {
        for (uint32_t y = 0; y < picture->height; ++y) {
            png_read_row(job->png, job->pixels + y * picture->stride, NULL);
        }
    }
    png_read_end(job->png, NULL);
}

static void try_reading(png_job *job, titellus_picture *picture) {
    if (setjmp(png_jmpbuf(job->png)) == 0) {
        read_picture(job, picture);
    }
}

const char *load_png(const char *path, bool any_colours, titellus_picture *picture, uint8_t **pixels) {
    png_job job = {
        .file = (strcmp(path, "-") == 0) ? stdin : fopen(path, "rb"),
        .any_colours = any_colours,
        .trouble = "is not a sound PNG picture",
    };
    if (job.file == NULL) {
        return "cannot be read";
    }
    job.png = png_create_read_struct(PNG_LIBPNG_VER_STRING, &job, keep_error, note_warning);
    job.info = (job.png != NULL) ? png_create_info_struct(job.png) : NULL;
    if (job.info == NULL) {
        job.error = "needs more memory than there is";
    } else {
        try_reading(&job, picture);
    }
    png_destroy_read_struct(&job.png, &job.info, NULL);
    (void)fclose(job.file);
    if (job.error != NULL) {
        free(job.pixels);
        return job.error;
    }
    picture->pixels = job.pixels;
    *pixels = job.pixels;
    return NULL;
}

static void write_picture(png_job *job, const titellus_picture *picture) {
    png_init_io(job->png, job->file);
    png_set_user_limits(job->png, MAX_SIDE, MAX_SIDE);
    png_set_IHDR(job->png, job->info, picture->width, picture->height, 8,
                 (picture->layout == TITELLUS_RGBA) ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_sRGB(job->png, job->info, PNG_sRGB_INTENT_PERCEPTUAL);
    png_write_info(job->png, job->info);
    for (uint32_t y = 0; y < picture->height; ++y) {
        png_write_row(job->png, picture->pixels + y * picture->stride);
    }
    png_write_end(job->png, NULL);
}

static void try_writing(png_job *job, const titellus_picture *picture) {
    if (setjmp(png_jmpbuf(job->png)) == 0) {
        write_picture(job, picture);
    }
}

const char *save_png(const char *path, const titellus_picture *picture) {
    out_file out;
    if (!open_out(path, &out)) {
        return "cannot be written";
    }
    png_job job = {.file = out.stream, .trouble = "cannot be written"};
    job.png = png_create_write_struct(PNG_LIBPNG_VER_STRING, &job, keep_error, note_warning);
    job.info = (job.png != NULL) ? png_create_info_struct(job.png) : NULL;
    if (job.info == NULL) {
        job.error = "needs more memory than there is";
    } else {
        try_writing(&job, picture);
    }
    png_destroy_write_struct(&job.png, &job.info);
    const bool is_saved = close_out(&out, job.error == NULL);
    return (is_saved || job.error != NULL) ? job.error : "cannot be written";
}
