#ifndef TIT_PHOTO_CONTEXTS_H
#define TIT_PHOTO_CONTEXTS_H

#include "photo.h"

/*
 * The smaller way to code a photograph: what lies around a sample says in which of many ANS codes its number is
 * written. All channels of a light one are guessed by the gradient or a mean. Others have the weighted guess of the
 * format besides, whose own errors say more, but which takes both sides about twice as long. Channels that lose little
 * by it do without, see photo_ways.h.
 */
bool tit_photo_code_by_contexts(tit_photo *photo, tit_pool *pool, const tit_pixels *pixels, uint32_t group_dim,
                                bool is_light, bool plain);

#endif
