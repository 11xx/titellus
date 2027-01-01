#ifndef TIT_MAKE_FILE_H
#define TIT_MAKE_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A random file, as a writer that knows all parts of the format could have made it, and what it shows. It is worked out
 * here without the reader, so that both can be compared.
 */
typedef struct made_file {
    uint8_t *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    bool has_alpha;
    bool has_profile; /* of random bytes, which readers that look into it refuse */
    bool is_multiplied; /* the colours by alpha */
    bool is_exact; /* otherwise some samples have a fraction, and a reader may refuse the file */
    uint8_t *rgba; /* null for a rough file */
} made_file;

/* The same seed makes the same file. In a rough one, about one in so many numbers is wrong; 0 makes a sound file. */
void made_file_open(uint64_t seed, uint32_t rough, made_file *file);
/* A sound file with one photograph that is large enough for lanes to read many groups side by side. */
void made_photo_open(uint64_t seed, made_file *file);
/* The same with a tree of up to hundreds of leaves. */
void made_learned_open(uint64_t seed, made_file *file);
/* The same with a tree of thousands, in low groups. */
void made_large_open(uint64_t seed, made_file *file);
/* The same as a photograph in grey, with a tree that asks for a slope beyond the largest number, which none can be. */
void made_steepest_open(uint64_t seed, made_file *file);
void made_file_close(made_file *file);

#endif
