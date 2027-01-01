#include "photo.h"

#include "cpu.h"
#include "memory.h"
#include "photo_pairs.h"
#include "photo_quick.h"
#include "photo_contexts.h"

enum {
    WEIGHTED_PIXELS = 1 << 18, /* up to here it takes a few milliseconds at most, and saves a tenth or more */
    SMALL_GROUP = 128,
    SMALL_GROUPS_PIXELS = 1 << 22, /* up to here large groups are too few for readers with many lanes and threads */
    LARGE_GROUP = 256,
};

static uint64_t area_of(const tit_pixels *pixels) {
    return (uint64_t)pixels->width * pixels->height;
}

static bool is_weighted(const tit_pixels *pixels) {
    return area_of(pixels) <= WEIGHTED_PIXELS || pixels->pace == TIT_PHOTO_UNHURRIED;
}

uint32_t tit_photo_group_dim(const tit_pixels *pixels) {
    const bool fits = tit_section_count(pixels->width, pixels->height, SMALL_GROUP) <= TIT_MAX_SECTIONS;
    return ((is_weighted(pixels) || area_of(pixels) <= SMALL_GROUPS_PIXELS) && fits) ? SMALL_GROUP : LARGE_GROUP;
}

static uint64_t size_of(const tit_photo *photo) {
    uint64_t size = photo->shared.size;
    for (uint32_t i = 0; i < photo->group_count; ++i) {
        size += photo->groups[i].size;
    }
    return size;
}

static bool code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim, bool plain) {
    assert((pixels->view != NULL) != (pixels->cells != NULL));
    const bool weighted = is_weighted(pixels);
    if (weighted || (pixels->pace != TIT_PHOTO_HURRIED && !pixels->has_alpha)) {
        return tit_photo_code_by_contexts(photo, pool, pixels, group_dim, !weighted, plain);
    }
    const tit_pairs_result pairs =
        pixels->has_alpha ? TIT_PAIRS_UNSUITED : tit_photo_code_pairs(photo, pool, pixels, group_dim, plain, false);
    if (pairs != TIT_PAIRS_DOUBTFUL) {
        return (pairs == TIT_PAIRS_UNSUITED) ? tit_photo_code_quickly(photo, pool, pixels, group_dim, plain)
                                             : pairs == TIT_PAIRS_DONE;
    }
    tit_photo other;
    const bool ok = tit_photo_code_quickly(&other, pool, pixels, group_dim, plain);
    if (ok && size_of(&other) < size_of(photo)) {
        const tit_photo larger = *photo;
        *photo = other;
        other = larger;
    }
    if (ok) {
        tit_photo_release(&other);
    } else {
        tit_photo_release(photo);
    }
    return ok;
}

bool tit_photo_code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim) {
    return code(photo, pool, pixels, group_dim, !tit_cpu_has_vectors());
}

bool tit_photo_code_plainly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim) {
    return code(photo, pool, pixels, group_dim, true);
}

void tit_photo_release(tit_photo *photo) {
    for (uint32_t i = 0; photo->group_bits != NULL && i < photo->group_count; ++i) {
        tit_drop(photo->group_bits[i].data);
    }
    tit_drop(photo->group_bits);
    tit_drop(photo->groups);
    tit_drop(photo->shared_bits.data);
    *photo = (tit_photo){0};
}
