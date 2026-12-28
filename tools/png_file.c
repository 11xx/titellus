#include "png_file.h"

#include <stdio.h>
#include <stdlib.h>

#include <png.h>

enum {
    MAX_SIDE = 1 << 30,
};

/* What has to survive the jump out of libpng when it finds an error. */
typedef struct png_job {
    FILE *file;
    png_structp png;
    png_infop info;
    uint8_t *pixels;
    const char *error;
} png_job;

static void keep_error(png_structp png, png_const_charp message) {
    png_job *job = png_get_error_ptr(png);
    (void)message; /* it does not outlast libpng's memory */
    job->error = "is not a sound PNG picture, or its disk is full";
    png_longjmp(png, 1);
}

static void ignore_warning(png_structp png, png_const_charp message) {
    (void)png;
    (void)message;
}

/* Reads rows as they are, but for palettes, grey and small depths, which become whole bytes of RGB. */
static void read_picture(png_job *job, titellus_picture *picture) {
    png_init_io(job->png, job->file);
    png_set_user_limits(job->png, MAX_SIDE, MAX_SIDE);
    png_read_info(job->png, job->info);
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

const char *load_png(const char *path, titellus_picture *picture, uint8_t **pixels) {
    png_job job = {.file = fopen(path, "rb")};
    if (job.file == NULL) {
        return "cannot be read";
    }
    png_job *kept = &job; /* so that nothing about it lives in registers when libpng jumps */
    job.png = png_create_read_struct(PNG_LIBPNG_VER_STRING, kept, keep_error, ignore_warning);
    job.info = (job.png != NULL) ? png_create_info_struct(job.png) : NULL;
    if (job.info == NULL) {
        job.error = "needs more memory than there is";
    } else if (setjmp(png_jmpbuf(job.png)) == 0) {
        read_picture(kept, picture);
    }
    png_destroy_read_struct(&kept->png, &kept->info, NULL);
    (void)fclose(kept->file);
    if (kept->error != NULL) {
        free(kept->pixels);
        return kept->error;
    }
    picture->pixels = kept->pixels;
    *pixels = kept->pixels;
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

const char *save_png(const char *path, const titellus_picture *picture) {
    png_job job = {.file = fopen(path, "wb")};
    if (job.file == NULL) {
        return "cannot be written";
    }
    png_job *kept = &job;
    job.png = png_create_write_struct(PNG_LIBPNG_VER_STRING, kept, keep_error, ignore_warning);
    job.info = (job.png != NULL) ? png_create_info_struct(job.png) : NULL;
    if (job.info == NULL) {
        job.error = "needs more memory than there is";
    } else if (setjmp(png_jmpbuf(job.png)) == 0) {
        write_picture(kept, picture);
    }
    png_destroy_write_struct(&kept->png, &kept->info);
    if (fclose(kept->file) != 0 && kept->error == NULL) {
        kept->error = "cannot be written";
    }
    return kept->error;
}
