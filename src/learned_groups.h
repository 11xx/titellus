#ifndef TIT_LEARNED_GROUPS_H
#define TIT_LEARNED_GROUPS_H

#include "photo.h"

/*
 * Pixels that are too many colours for a palette, and too often equal to their neighbours for a photograph: icons and
 * small pictures, above all. All groups share a tree that is learned from a part of them.
 *
 * As tit_photo_code, but for cells alone. fits says whether the pixels are such, and so whether there is something to
 * release.
 */
bool tit_learned_groups_code(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                             bool *fits);

/* The same bytes without vector instructions, for tests. */
bool tit_learned_groups_code_plainly(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                     bool *fits);

#endif
