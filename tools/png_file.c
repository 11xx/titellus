#include "png_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>

#include "out_file.h"

enum {
    MAX_SIDE = 1 << 30,
};

/* What has to survive the jump out of libpng at an error, so the function that jumps back only points to it. */
struct png_source {
    FILE *file;
    png_structp png;
    png_infop info;
    uint8_t *pixels; /* of a picture that is read whole, or room for rows that are written */
    size_t stride;
    uint32_t height;
    bool any_colours; /* take them for sRGB whatever the file says */
    bool lost_colours; /* a chunk about them could not be used */
    titellus_colour colour;
    uint8_t *profile;
    uint16_t *wide; /* a row of samples that have fewer bits than 16, or null */
    const char *trouble; /* what to say when libpng finds an error */
    const char *error;
};

typedef png_source png_job;

static const char no_memory[] = "needs more memory than there is";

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

/* Whether the gamma and the points of the primaries are those of sRGB, or left out. */
static bool has_srgb_numbers(const png_job *job) {
    static const double wanted[8] = {0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06};
    double gamma;
    double p[8];
    bool same = png_get_gAMA(job->png, job->info, &gamma) == 0U || is_near(gamma, 1.0 / 2.2);
    if (png_get_cHRM(job->png, job->info, &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6], &p[7]) != 0U) {
        for (uint32_t i = 0; i < 8U; ++i) {
            same = same && is_near(p[i], wanted[i]);
        }
    }
    return same;
}

/* Finds out what the colours are; what says it best comes first. False when a JPEG XL file cannot say the same. */
static bool find_colours(png_job *job, titellus_rows *rows) {
    png_structp png = job->png;
    png_infop info = job->info;
#ifdef PNG_cICP_SUPPORTED
    png_byte matrix;
    png_byte full;
    if (png_get_cICP(png, info, &job->colour.primaries, &job->colour.transfer, &matrix, &full) != 0U) {
        rows->colour = &job->colour;
        return matrix == 0U && full == 1U; /* the library knows which of the others it can name */
    }
#endif
    int intent;
    if (png_get_sRGB(png, info, &intent) != 0U) { /* also when libpng knows the profile */
        return true;
    }
    png_charp name;
    int method;
    png_bytep profile;
    png_uint_32 size;
    if (png_get_iCCP(png, info, &name, &method, &profile, &size) != 0U) {
        job->profile = malloc(size);
        if (job->profile == NULL) {
            return false;
        }
        memcpy(job->profile, profile, size);
        job->colour = (titellus_colour){.profile = job->profile, .profile_size = size};
        rows->colour = &job->colour;
        return true;
    }
    return !job->lost_colours && has_srgb_numbers(job);
}

static bool is_little_endian(void) {
    const uint16_t one = 1;
    uint8_t first;
    memcpy(&first, &one, 1U);
    return first == 1U;
}

/* How many bits all samples stand for, or 16. */
static uint32_t find_bits(const png_job *job) {
    png_color_8p bits;
    if (png_get_sBIT(job->png, job->info, &bits) == 0U) {
        return 16U;
    }
    const png_byte type = png_get_color_type(job->png, job->info);
    const bool has_colour = (type & PNG_COLOR_MASK_COLOR) != 0U;
    const uint32_t first = has_colour ? bits->red : bits->gray;
    const bool same = (!has_colour || (bits->green == first && bits->blue == first)) &&
                      ((type & PNG_COLOR_MASK_ALPHA) == 0U || bits->alpha == first);
    return (same && first >= 8U && first < 16U) ? first : 16U;
}

/* The nearest number of 16 bits for one of so many. */
static uint32_t widen(uint32_t sample, uint32_t most) {
    return (sample * 65535U + most / 2U) / most;
}

/* Takes the samples of a whole picture for numbers of so many bits, if that is what all of them are. */
static bool narrow_samples(const png_job *job, uint32_t bits) {
    const uint32_t most = (1U << bits) - 1U;
    const size_t count = job->stride / sizeof(uint16_t) * job->height;
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < count; ++i) {
            uint16_t wide;
            memcpy(&wide, job->pixels + i * sizeof wide, sizeof wide);
            const uint16_t sample = (uint16_t)((wide * most + 32767U) / 65535U);
            if (pass == 0 && widen(sample, most) != wide) {
                return false;
            }
            if (pass == 1) {
                memcpy(job->pixels + i * sizeof wide, &sample, sizeof sample);
            }
        }
    }
    return true;
}

static titellus_layout find_layout(uint32_t channels, bool is_deep) {
    static const titellus_layout layouts[2][4] = {
        {TITELLUS_GREY, TITELLUS_GREY_ALPHA, TITELLUS_RGB, TITELLUS_RGBA},
        {TITELLUS_GREY16, TITELLUS_GREY_ALPHA16, TITELLUS_RGB16, TITELLUS_RGBA16},
    };
    return layouts[is_deep ? 1 : 0][channels - 1U];
}

static void read_whole(png_job *job, int passes) {
    job->pixels = (job->height <= SIZE_MAX / job->stride) ? malloc(job->stride * job->height) : NULL;
    if (job->pixels == NULL) {
        job->error = "is too large";
        return;
    }
    for (int pass = 0; pass < passes; ++pass) {
        for (uint32_t y = 0; y < job->height; ++y) {
            png_read_row(job->png, job->pixels + y * job->stride, NULL);
        }
    }
    png_read_end(job->png, NULL);
}

/* Reads what stands before the rows, which are left as they are but for palettes and small depths. */
static void read_front(png_job *job, titellus_rows *rows) {
    png_init_io(job->png, job->file);
    png_set_user_limits(job->png, MAX_SIDE, MAX_SIDE);
    png_set_keep_unknown_chunks(job->png, PNG_HANDLE_CHUNK_ALWAYS, (png_const_bytep) "acTL", 1);
    png_read_info(job->png, job->info);
    png_unknown_chunkp chunks;
    if (png_get_unknown_chunks(job->png, job->info, &chunks) > 0) {
        job->error = "is animated, and only still pictures can be kept";
        return;
    }
    if (!job->any_colours && !find_colours(job, rows)) {
        job->error = "has colours that cannot be kept; -s takes them for sRGB";
        return;
    }
    const bool is_deep = png_get_bit_depth(job->png, job->info) == 16U;
    const uint32_t bits = is_deep ? find_bits(job) : 16U;
    png_set_expand(job->png);
    if (is_deep && is_little_endian()) {
        png_set_swap(job->png);
    }
    const int passes = png_set_interlace_handling(job->png);
    png_read_update_info(job->png, job->info);
    rows->width = png_get_image_width(job->png, job->info);
    rows->height = png_get_image_height(job->png, job->info);
    rows->layout = find_layout(png_get_channels(job->png, job->info), is_deep);
    job->height = rows->height;
    job->stride = png_get_rowbytes(job->png, job->info);
    if (passes > 1 || bits < 16U) { /* whether all samples have so many bits, only all of them tell */
        read_whole(job, passes);
    }
    if (job->error == NULL && bits < 16U && narrow_samples(job, bits)) {
        rows->bits = bits;
    }
}

static void try_front(png_job *job, titellus_rows *rows) {
    if (setjmp(png_jmpbuf(job->png)) == 0) {
        read_front(job, rows);
    }
}

/* The jump comes back to the call that reads, whichever thread makes it. */
static bool read_rows(void *context, uint32_t first_row, uint32_t rows, uint8_t *pixels, size_t stride) {
    png_job *job = context;
    if (setjmp(png_jmpbuf(job->png)) != 0) {
        return false;
    }
    for (uint32_t y = 0; y < rows; ++y) {
        if (job->pixels != NULL) {
            memcpy(pixels + y * stride, job->pixels + (first_row + y) * job->stride, job->stride);
        } else {
            png_read_row(job->png, pixels + y * stride, NULL);
        }
    }
    if (job->pixels == NULL && first_row + rows == job->height) {
        png_read_end(job->png, NULL);
    }
    return true;
}

const char *close_png(png_source *source) {
    if (source == NULL) {
        return NULL;
    }
    const char *error = source->error;
    png_destroy_read_struct(&source->png, &source->info, NULL);
    (void)fclose(source->file);
    free(source->pixels);
    free(source->profile);
    free(source);
    return error;
}

const char *open_png(const char *path, bool any_colours, png_source **source, titellus_rows *rows) {
    FILE *file = (strcmp(path, "-") == 0) ? stdin : fopen(path, "rb");
    if (file == NULL) {
        return "cannot be read";
    }
    png_job *job = calloc(1, sizeof *job);
    if (job == NULL) {
        (void)fclose(file);
        return no_memory;
    }
    *job = (png_job){.file = file, .any_colours = any_colours, .trouble = "is not a sound PNG picture"};
    job->png = png_create_read_struct(PNG_LIBPNG_VER_STRING, job, keep_error, note_warning);
    job->info = (job->png != NULL) ? png_create_info_struct(job->png) : NULL;
    titellus_rows found = {.read = read_rows, .context = job};
    if (job->info == NULL) {
        job->error = no_memory;
    } else {
        try_front(job, &found);
    }
    if (job->error != NULL) {
        return close_png(job);
    }
    *source = job;
    *rows = found;
    return NULL;
}

/* The type of a PNG for a layout of RGB or grey. */
static int find_type(titellus_layout layout) {
    switch (layout) {
    case TITELLUS_GREY:
    case TITELLUS_GREY16:
        return PNG_COLOR_TYPE_GRAY;
    case TITELLUS_GREY_ALPHA:
    case TITELLUS_GREY_ALPHA16:
        return PNG_COLOR_TYPE_GRAY_ALPHA;
    case TITELLUS_RGBA:
    case TITELLUS_RGBA16:
        return PNG_COLOR_TYPE_RGBA;
    default:
        return PNG_COLOR_TYPE_RGB;
    }
}

static void write_colours(png_job *job, const titellus_colour *colour) {
    if (colour == NULL) {
        png_set_sRGB(job->png, job->info, PNG_sRGB_INTENT_PERCEPTUAL);
    } else if (colour->profile != NULL) {
        job->trouble = "cannot hold the colour profile; -s takes the colours for sRGB";
        png_set_benign_errors(job->png, 0); /* rather than a picture without it */
        png_set_iCCP(job->png, job->info, "ICC profile", PNG_COMPRESSION_TYPE_BASE, colour->profile,
                     (png_uint_32)colour->profile_size);
    } else {
#ifdef PNG_cICP_SUPPORTED
        png_set_cICP(job->png, job->info, colour->primaries, colour->transfer, 0, 1);
#else
        job->error = "cannot name the colours with this libpng; -s takes them for sRGB";
#endif
    }
}

static bool is_deep(const titellus_rows *rows) {
    return rows->layout >= TITELLUS_RGB16;
}

/* How many bits samples of 16 stand for. */
static uint32_t bits_of(const titellus_rows *rows) {
    return (is_deep(rows) && rows->bits != 0U) ? rows->bits : 16U;
}

static void write_row(const png_job *job, const uint8_t *row, uint32_t bits) {
    for (size_t i = 0; job->wide != NULL && i < job->stride / sizeof *job->wide; ++i) {
        uint16_t sample;
        memcpy(&sample, row + i * sizeof sample, sizeof sample);
        job->wide[i] = (uint16_t)widen(sample, (1U << bits) - 1U);
    }
    png_write_row(job->png, (job->wide != NULL) ? (png_const_bytep)job->wide : row);
}

static void write_front(png_job *job, const titellus_rows *rows) {
    png_write_info(job->png, job->info);
    job->trouble = "cannot be written";
    if (is_deep(rows) && is_little_endian()) {
        png_set_swap(job->png);
    }
}

static void write_picture(png_job *job, const titellus_rows *rows, uint32_t rows_at_once) {
    const uint32_t bits = bits_of(rows);
    png_init_io(job->png, job->file);
    png_set_user_limits(job->png, MAX_SIDE, MAX_SIDE);
    png_set_IHDR(job->png, job->info, rows->width, rows->height, is_deep(rows) ? 16 : 8, find_type(rows->layout),
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    write_colours(job, rows->colour);
    if (job->error != NULL) {
        return;
    }
    if (bits < 16U) {
        const png_byte used = (png_byte)bits;
        const png_color_8 all = {.red = used, .green = used, .blue = used, .gray = used, .alpha = used};
        png_set_sBIT(job->png, job->info, &all);
    }
    for (uint32_t y = 0; y < rows->height; ++y) {
        const uint32_t row = y % rows_at_once;
        const uint32_t count = (rows->height - y < rows_at_once) ? rows->height - y : rows_at_once;
        if (row == 0U && !rows->read(rows->context, y, count, job->pixels, job->stride)) {
            job->error = "has rows that cannot be read";
            return;
        }
        if (y == 0U) { /* nothing is written before the first rows are there */
            write_front(job, rows);
        }
        write_row(job, job->pixels + row * job->stride, bits);
    }
    png_write_end(job->png, NULL);
}

static size_t pixel_bytes(titellus_layout layout) {
    const int type = find_type(layout);
    const size_t samples =
        (((type & PNG_COLOR_MASK_COLOR) != 0) ? 3U : 1U) + (((type & PNG_COLOR_MASK_ALPHA) != 0) ? 1U : 0U);
    return (layout >= TITELLUS_RGB16) ? samples * 2U : samples;
}

static void try_writing(png_job *job, const titellus_rows *rows, uint32_t rows_at_once) {
    if (setjmp(png_jmpbuf(job->png)) == 0) {
        write_picture(job, rows, rows_at_once);
    }
}

const char *save_png(const char *path, const titellus_rows *rows, uint32_t rows_at_once) {
    out_file out;
    if (!open_out(path, &out)) {
        return "cannot be written";
    }
    rows_at_once = (rows_at_once < rows->height) ? rows_at_once : rows->height;
    png_job job = {
        .file = out.stream,
        .trouble = "cannot be written",
        .stride = rows->width * pixel_bytes(rows->layout),
    };
    job.pixels = (rows_at_once <= SIZE_MAX / job.stride) ? malloc(job.stride * rows_at_once) : NULL;
    const bool is_narrow = bits_of(rows) < 16U;
    job.wide = is_narrow ? malloc(job.stride) : NULL;
    job.png = png_create_write_struct(PNG_LIBPNG_VER_STRING, &job, keep_error, note_warning);
    job.info = (job.png != NULL) ? png_create_info_struct(job.png) : NULL;
    if (job.info == NULL || job.pixels == NULL || (is_narrow && job.wide == NULL)) {
        job.error = no_memory;
    } else {
        try_writing(&job, rows, rows_at_once);
    }
    png_destroy_write_struct(&job.png, &job.info);
    free(job.pixels);
    free(job.wide);
    const bool is_saved = close_out(&out, job.error == NULL);
    return (is_saved || job.error != NULL) ? job.error : "cannot be written";
}
