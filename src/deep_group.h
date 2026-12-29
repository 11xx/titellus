#ifndef TIT_DEEP_GROUP_H
#define TIT_DEEP_GROUP_H

#include "photo_deep.h"
#include "symbols.h"

/* What both ways to write deep photographs share: the samples of a group, their transforms, and what comes first. */
enum {
    TIT_DEEP_GROUP = 256,
    TIT_DEEP_PADDING = 8, /* samples before and behind a row that may be read and changed */
    TIT_DEEP_STRIDE = TIT_DEEP_GROUP + 2 * TIT_DEEP_PADDING, /* of its samples */
    TIT_DEEP_LISTS = 2, /* one for all colours and one for alpha */
    TIT_NO_TRANSFORM = 0,
};

/*
 * The values that occur, in their order. Samples that use few of those that their bits allow, such as those of 8 bits
 * in a picture of 16, are written as places in this list, which differ as little as the 8 bits did.
 */
typedef struct tit_value_list {
    int32_t *values; /* or null when samples are written as they are */
    uint32_t count;
    int32_t step; /* from one to the next, about */
    uint16_t *places; /* of each value, some way behind it, as differences can be negative */
} tit_value_list;

typedef struct tit_deep_groups {
    const tit_deep_photo *photo;
    uint32_t channels;
    uint32_t columns;
    uint32_t count;
    tit_value_list lists[TIT_DEEP_LISTS];
    uint32_t listed; /* channels that have a list */
    int32_t step; /* that is taken for that of all lists */
} tit_deep_groups;

/* The place of a group. */
typedef struct tit_extent {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} tit_extent;

/* The samples of a group, whose rows are TIT_DEEP_STRIDE apart; those of alpha are always the last. */
typedef struct tit_deep_samples {
    int32_t *memory;
    int32_t *channels[TIT_DEEP_CHANNELS];
} tit_deep_samples;

tit_deep_groups tit_deep_groups_of(const tit_deep_photo *photo);
tit_extent tit_deep_extent(const tit_deep_groups *g, uint32_t index);

/*
 * Looks for few values, and lists them. In haste, samples that stand for bytes all get the same list. False when memory
 * runs out.
 */
bool tit_deep_list_values(tit_deep_groups *g, tit_pool *pool, bool in_haste);
void tit_deep_drop_lists(tit_deep_groups *g);

bool tit_deep_open_samples(tit_deep_samples *samples);

/* Reads the rows of a group from first up to but without end, or the places of their samples in the lists. */
void tit_deep_load_rows(const tit_deep_groups *g, const tit_deep_samples *samples, const tit_extent *e, uint32_t first,
                        uint32_t end);

/* The rows of a channel as the file counts them. */
int32_t *tit_deep_channel(const tit_deep_groups *g, const tit_deep_samples *samples, uint32_t channel);

/* What the changes from pixel to pixel take with each transform, about. */
typedef struct tit_transform_costs {
    uint64_t green;
    uint64_t luma;
} tit_transform_costs;

/* Adds those of one in step rows, from first up to but without end. Each needs the row above it. */
void tit_deep_weigh(const tit_deep_samples *samples, uint32_t width, uint32_t first, uint32_t end, uint32_t step,
                    tit_transform_costs *costs);
uint32_t tit_deep_cheaper(const tit_transform_costs *costs);
void tit_deep_transform(const tit_deep_samples *samples, uint32_t width, uint32_t first, uint32_t end,
                        uint32_t transform);

/* Beyond the token of any number, for the only way that numbers become tokens here. */
uint32_t tit_deep_tokens(const tit_deep_groups *g);

/* The start of a stream of samples, whose group has this transform. */
void tit_deep_put_header(const tit_deep_groups *g, tit_bits *out, uint32_t transform);

/* Adds the part of a tree that is about a channel, and returns where it begins. */
typedef uint32_t tit_add_channel(void *context, tit_tree *tree, uint32_t channel);

/*
 * Writes the tree and the codes for these counts, in which the last context is left to the lists. In a picture of one
 * group the header follows, and the lists are put before the symbols of lone, which is null for others.
 */
typedef struct tit_deep_shared {
    tit_counts *counts;
    uint32_t contexts;
    tit_codes *codes;
    tit_add_channel *add_channel;
    void *context;
    tit_symbols *lone;
    uint32_t transform; /* of the only group */
} tit_deep_shared;

bool tit_deep_put_shared(const tit_deep_groups *g, tit_pool *pool, const tit_deep_shared *shared, tit_bits *out);

#endif
