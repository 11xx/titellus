#ifndef TIT_LEARNED_WALK_H
#define TIT_LEARNED_WALK_H

#include "learned_samples.h"
#include "tree.h"

/* A tree in a form that is quick for whole rows, with room for them: each thread needs one of its own. */
typedef struct tit_learned_walk tit_learned_walk;

enum { TIT_WALK_LEAVES = 256 }; /* at most, so that the number of one is a byte */

/*
 * For what is under a node of a tree, whose leaves are numbered from below to above. widest is the width of the widest
 * plane. Null when memory runs out.
 */
tit_learned_walk *tit_learned_open_walk(const tit_tree *tree, uint32_t root, uint32_t widest, bool plain);
void tit_learned_close_walk(tit_learned_walk *walk);

/* Finds the leaf of each sample of a plane, and the number that is written there. */
void tit_learned_walk_plane(tit_learned_walk *walk, const tit_learned_plane *plane, uint8_t *leaves, uint16_t *numbers);

#endif
