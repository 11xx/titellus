#ifndef TIT_LEARNED_SAMPLES_H
#define TIT_LEARNED_SAMPLES_H

#include "entropy.h"
#include "tree.h"

/*
 * What a tree is learned from: for some samples of some planes, what each predictor leaves of them, and the answer to
 * each question that the tree may ask, as the number of cuts that lie below the property.
 */
enum {
    TIT_LEARNED_PREDICTORS = 6, /* the first of the format's; the weighted one takes readers long */
    TIT_LEARNED_PROPERTIES = 20, /* of the format's, from the first one on */
    TIT_LEARNED_CUTS = 31, /* of a property, at most */
    TIT_LEARNED_CLASSES = 16, /* of numbers, by size */
    TIT_LEARNED_MOST = UINT16_MAX, /* samples */
    TIT_LEARNED_LARGEST = 1 << 14, /* samples are below it, and so are their sizes */
};

typedef struct tit_learned_plane {
    const int16_t *samples;
    uint32_t width;
    uint32_t height;
    uint32_t channel; /* as the format counts them, those of a palette first */
    bool has_before; /* the plane before this one is of the same size and pixels */
    bool is_palette;
} tit_learned_plane;

/* Samples of a row that stand side by side. The rest of the row is only looked at. */
typedef struct tit_learned_stretch {
    const tit_learned_plane *plane;
    uint32_t y;
    uint32_t x;
    uint32_t count;
} tit_learned_stretch;

/* One sample. Trees are grown by sorting these. */
typedef struct tit_learned_record {
    uint8_t steps[TIT_LEARNED_PROPERTIES];
    uint8_t classes[TIT_LEARNED_PREDICTORS]; /* of what they leave */
    uint8_t unused[2];
    uint32_t number; /* of the sample */
} tit_learned_record;

typedef struct tit_learned_samples {
    uint32_t count;
    uint32_t stride; /* numbers from one predictor to the next */
    float share; /* so many samples of the planes there are for each of these */
    uint32_t properties; /* a bit for each one that may be asked about, and in the end for each one with cuts */
    uint16_t *numbers; /* those of the first predictor first; signs are folded in */
    int16_t *values; /* of the properties, those of the first one first, until these are cut */
    tit_learned_record *records;
    int16_t cuts[TIT_LEARNED_PROPERTIES][TIT_LEARNED_CUTS]; /* from the least one up */
    uint8_t cut_counts[TIT_LEARNED_PROPERTIES];
    bool plain; /* without vector instructions, for the same result */
} tit_learned_samples;

/* The surroundings of a row, for one thread. */
typedef struct tit_learned_look tit_learned_look;

/* Null when memory runs out. */
tit_learned_look *tit_learned_open_look(uint32_t widest, uint32_t properties, uint32_t predictors);
void tit_learned_close_look(tit_learned_look *look);

/*
 * Makes room for so many samples, which stand for all. properties has a bit for each question that may be asked. They
 * are then taken in any order and by any thread, each to its place, and cut in the end. The first and the last function
 * are false when memory runs out; close the samples all the same.
 */
bool tit_learned_open(tit_learned_samples *s, uint32_t count, uint64_t all, uint32_t properties, bool plain);
void tit_learned_take(tit_learned_samples *s, tit_learned_look *look, const tit_learned_stretch *stretch, uint32_t at);
bool tit_learned_cut(tit_learned_samples *s);
void tit_learned_close(tit_learned_samples *s);

/* A tree in a form that is quick for whole rows, with room for them: each thread needs one of its own. */
typedef struct tit_learned_walk tit_learned_walk;

/*
 * For a tree whose leaves have the codes 0, 1 and so on from below to above, and at most 256 of them. widest is the
 * width of the widest plane. Null when memory runs out.
 */
tit_learned_walk *tit_learned_open_walk(const tit_tree *tree, uint32_t widest, bool plain);
void tit_learned_close_walk(tit_learned_walk *walk);

/*
 * Finds the leaf of each sample of a plane, and the number that is written there. leaves may be null. marks may be null
 * too, or has something to add to the numbers of each leaf.
 */
void tit_learned_walk_plane(tit_learned_walk *walk, const tit_learned_plane *plane, const uint16_t *marks,
                            uint8_t *leaves, uint16_t *numbers);

#endif
