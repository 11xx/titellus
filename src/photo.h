#ifndef TIT_PHOTO_H
#define TIT_PHOTO_H

#include "frame.h"
#include "pool.h"
#include "view.h"

/*
 * Codes pictures whose neighbouring pixels are alike but seldom equal: photographs, and sheets of photographs and
 * icons cut from a screen.
 */

/* How much time there is for the pixels. */
typedef enum tit_photo_pace {
    TIT_PHOTO_USUAL,
    TIT_PHOTO_UNHURRIED, /* for the way that takes longest and makes least of them, however many there are */
    TIT_PHOTO_HURRIED, /* as when the next frame of a film waits, or for a photograph that is small */
} tit_photo_pace;

/* Pixels in one of two forms. Exactly one of the two pointers is not null. */
typedef struct tit_pixels {
    const tit_view *view; /* its alpha is ignored unless has_alpha is set */
    const uint32_t *const *cells; /* a pointer for each row; the fourth channel of cells is 0 */
    uint32_t width;
    uint32_t height;
    bool has_alpha;
    tit_photo_pace pace;
} tit_pixels;

/* The sections of a frame without patches. For a picture of one group, shared is empty and groups has one entry. */
typedef struct tit_photo {
    tit_section shared;
    tit_section *groups;
    uint32_t group_count;
    tit_bits shared_bits;
    tit_bits *group_bits;
} tit_photo;

/*
 * The best size of groups for these pixels. Small ones are read side by side by more threads, and cost next to nothing
 * where each pixel takes many bits to write.
 */
uint32_t tit_photo_group_dim(const tit_pixels *pixels);

/*
 * A cell is a pixel with 9 bits a channel in two's complement, red lowest, then green and blue. group_dim is a power
 * of two from TIT_MIN_GROUP_DIM to TIT_MAX_GROUP_DIM. False when memory runs out, with nothing to release.
 */
bool tit_photo_code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim);

/* The same bytes without vector instructions, for tests. */
bool tit_photo_code_plainly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim);
void tit_photo_release(tit_photo *photo);

#endif
