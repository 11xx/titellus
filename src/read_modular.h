#ifndef TIT_READ_MODULAR_H
#define TIT_READ_MODULAR_H

#include "read_tree.h"
#include "read_weighted.h"

/*
 * A stream of coded planes. It begins with a list of transforms, each of which changes what planes there are; the
 * samples of these follow, and undoing the transforms from last to first gives the planes that were asked for.
 */
enum {
    TIT_MAX_PLANES = 4096,
    TIT_ANY_SIZE = INT32_MAX,
};

typedef struct tit_plane {
    int32_t *data; /* null for a plane without samples, and before it is needed */
    size_t stride;
    uint32_t width;
    uint32_t height;
    int32_t shift_x; /* how often it was halved; -1 for a palette */
    int32_t shift_y;
    bool borrowed;
} tit_plane;

typedef enum tit_transform_kind {
    TIT_TRANSFORM_COLOUR = 0,
    TIT_TRANSFORM_PALETTE,
    TIT_TRANSFORM_SQUEEZE,
} tit_transform_kind;

/* Halves planes; what is lost goes to planes of its own. */
typedef struct tit_squeeze {
    bool horizontal;
    bool in_place; /* the new planes stand right behind, and not at the end */
    uint32_t first;
    uint32_t count;
} tit_squeeze;

typedef struct tit_transform {
    tit_transform_kind kind;
    uint32_t first; /* plane, of colour and palette */
    bool on_palettes; /* it changed the planes of palettes themselves */
    uint32_t colour_type;
    uint32_t planes; /* that a palette stands for */
    uint32_t deltas; /* the first colours of a palette, which are added to a prediction */
    tit_predictor predictor; /* for those */
    tit_squeeze *squeezes;
    uint32_t squeeze_count;
} tit_transform;

typedef struct tit_modular {
    tit_plane *planes;
    uint32_t count;
    uint32_t capacity;
    uint32_t meta; /* the first planes hold palettes */
    tit_transform *transforms;
    uint32_t transform_count;
    tit_weights weights;
    bool shares_coding; /* uses the tree and codes of the frame */
    uint32_t depth; /* bits of a sample */
} tit_modular;

static inline bool tit_plane_is_empty(const tit_plane *p) {
    return p->width == 0U || p->height == 0U;
}

/* Starts a stream without planes. */
void tit_modular_open(tit_modular *m, uint32_t depth);
void tit_modular_close(tit_guard *guard, tit_modular *m);

/* Puts a plane before the one with this number. Its samples are borrowed, or null. */
titellus_status tit_modular_insert(tit_guard *guard, tit_modular *m, uint32_t at, tit_plane plane);
void tit_modular_remove(tit_guard *guard, tit_modular *m, uint32_t at, uint32_t count);

/* Gives a plane room for its samples if it has none; they are zero or undefined. */
titellus_status tit_plane_reserve(tit_guard *guard, tit_plane *plane, bool zero);

/* Reads the front of a stream and changes the planes as its transforms ask. */
titellus_status tit_modular_read_front(tit_guard *guard, tit_in *in, tit_modular *m);

/* How many planes a stream holds itself: palettes, and the others up to the first with a side longer than this. */
uint32_t tit_modular_here(const tit_modular *m, uint32_t longest);

/* Reads the samples of the first planes. shared may be null when the frame has no tree of its own. */
titellus_status tit_modular_read_planes(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t count, uint32_t stream,
                                        const tit_coding *shared);

/*
 * Reads only the first planes of a stream that shares its coding, and leaves symbols where the next number
 * comes from. Closing them is up to the caller, also when this fails.
 */
titellus_status tit_modular_read_first(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t count, uint32_t stream,
                                       const tit_coding *shared, tit_symbols *symbols);

/*
 * Takes the rows of a plane, which are only there during the call. In columns outside of those from from up to but
 * without to, a row equals the one before.
 */
typedef struct tit_row_sink {
    void (*take)(void *context, uint32_t y, const int32_t *row, uint32_t from, uint32_t to);
    void *context;
} tit_row_sink;

/* The same for a stream of one plane and no transforms, whose rows are handed on and not kept. */
titellus_status tit_modular_read_rows(tit_guard *guard, tit_in *in, tit_modular *m, uint32_t stream,
                                      const tit_coding *shared, const tit_row_sink *sink);

/* What a sample is predicted as, by the predictors that need no memory. */
int64_t tit_predict(tit_predictor predictor, const tit_near *near);

/* Collects what stands around a sample, with stand-ins at the edges of the plane. */
tit_near tit_near_at(const tit_plane *plane, const int32_t *row, uint32_t x, uint32_t y);

#endif
