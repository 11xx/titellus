#include "read_patches.h"

enum {
    LEAST_SOURCES = 1024,
    PATCHES_PER_SOURCE = 4,
    PLANES = 3 + TIT_MAX_EXTRAS,
    EXACT_LIMIT = 1 << 20, /* samples beyond it are not multiplied */
    STEPS_AT_ONCE = 1024,
    SPENT_AT_ONCE = 4096,
    MODES_ALONE = 3, /* the first modes, behind which nothing else is said about a blend */
};

/* What the numbers of a list of patches are about, each kind being a context of its own. */
enum {
    IN_SOURCE_COUNT = 0,
    IN_SLOT,
    IN_SIZE,
    IN_SOURCE_PLACE,
    IN_PLACE,
    IN_MODE,
    IN_STEP,
    IN_COUNT,
    IN_ALPHA,
    IN_CLAMP,
    PATCH_CONTEXTS,
};

/* What is needed while reading a list. */
typedef struct patch_reader {
    tit_guard *guard;
    tit_in *in;
    tit_symbols symbols;
    const tit_frame_header *frame;
    uint32_t extras;
    uint64_t most; /* patches */
    bool steps_only; /* behind the first place of a source */
} patch_reader;

static uint32_t next(patch_reader *r, uint32_t context) {
    return tit_symbols_read(&r->symbols, context, r->in);
}

/* Makes room for this many more items in a list that grows. */
static bool reserve(tit_guard *guard, void **items, size_t size, uint32_t count, uint32_t more, uint32_t *capacity) {
    if (more <= *capacity - count) {
        return true;
    }
    const size_t grown = ((size_t)count + more) * 2U;
    void *memory = (grown <= UINT32_MAX) ? tit_guard_grow(guard, *items, grown, size) : NULL;
    if (memory == NULL) {
        tit_guard_fail(guard, TITELLUS_TOO_LARGE);
        return false;
    }
    *items = memory;
    *capacity = (uint32_t)grown;
    return true;
}

static titellus_status read_source(patch_reader *r, const tit_frame_header *const *slots, tit_patch_source *s) {
    s->slot = next(r, IN_SLOT);
    if (s->slot >= TIT_SLOTS || slots[s->slot] == NULL) {
        return TITELLUS_DAMAGED;
    }
    const tit_frame_header *from = slots[s->slot];
    s->left = next(r, IN_SOURCE_PLACE);
    s->top = next(r, IN_SOURCE_PLACE);
    s->width = next(r, IN_SIZE);
    s->height = next(r, IN_SIZE);
    if (s->width >= from->width || s->height >= from->height || s->width >= r->frame->width ||
        s->height >= r->frame->height) {
        return TITELLUS_DAMAGED;
    }
    s->width += 1U;
    s->height += 1U;
    if (s->left > from->width - s->width || s->top > from->height - s->height) {
        return TITELLUS_DAMAGED;
    }
    return from->keeps_itself ? TITELLUS_OK : TITELLUS_DAMAGED;
}

static bool read_patch_blend(patch_reader *r, tit_blend *blend) {
    static const uint8_t modes[8] = {TIT_BLEND_KEEP, TIT_BLEND_REPLACE, TIT_BLEND_ADD,      TIT_BLEND_MULTIPLY,
                                     TIT_BLEND_OVER, TIT_BLEND_UNDER,   TIT_BLEND_ADD_OVER, TIT_BLEND_ADD_UNDER};
    const uint32_t mode = next(r, IN_MODE);
    if (mode >= sizeof modes) {
        return false;
    }
    const bool uses_alpha = mode >= 4U;
    const uint32_t alpha = (uses_alpha && r->extras > 1U) ? next(r, IN_ALPHA) : 0U;
    if (alpha > 0U && alpha >= r->extras) {
        return false;
    }
    const bool clamps = (uses_alpha || modes[mode] == TIT_BLEND_MULTIPLY) && next(r, IN_CLAMP) != 0U;
    *blend = (tit_blend){.mode = modes[mode], .alpha = (uint8_t)alpha, .clamps = clamps};
    return true;
}

/* Reads the blends of a patch behind the lists that are there. A list like the one before is used again. */
static titellus_status read_patch_blends(patch_reader *r, tit_patches *p, tit_patch *patch) {
    const uint32_t planes = r->extras + 1U;
    void *blends = p->blends;
    if (!reserve(r->guard, &blends, sizeof *p->blends, p->blend_count, planes, &p->blend_capacity)) {
        return tit_guard_status(r->guard);
    }
    p->blends = blends;
    tit_blend *list = p->blends + p->blend_count;
    bool same = p->blend_count > 0U;
    for (uint32_t i = 0; i < planes; ++i) {
        if (!read_patch_blend(r, &list[i])) {
            return TITELLUS_DAMAGED;
        }
        const tit_blend *before = list + i - (same ? planes : 0U);
        same =
            same && list[i].mode == before->mode && list[i].alpha == before->alpha && list[i].clamps == before->clamps;
    }
    patch->blends = p->blend_count - (same ? planes : 0U);
    p->blend_count += same ? 0U : planes;
    return TITELLUS_OK;
}

/* Whether all patches of a list are blended in the same way without a bit that says so: the token is the mode. */
static bool has_lone_blend(const patch_reader *r) {
    const tit_codes *c = r->symbols.codes;
    const uint32_t code = c->map[IN_MODE];
    const int32_t mode = c->lone[code];
    return !c->copies && r->extras == 0U && mode >= 0 && mode < MODES_ALONE && mode < 1 << c->configs[code].split;
}

/* Reads the places of patches that follow another one of the same source and blend as it does. */
static titellus_status read_steps(patch_reader *r, tit_patches *p, tit_patch patch, uint64_t count) {
    const tit_patch_source *s = &p->sources[patch.source];
    const int64_t most_left = (int64_t)r->frame->width - s->width;
    const int64_t most_top = (int64_t)r->frame->height - s->height;
    const uint32_t code = r->symbols.codes->map[IN_STEP];
    int64_t left = patch.left;
    int64_t top = patch.top;
    while (count > 0U) {
        const uint32_t some = (count < STEPS_AT_ONCE) ? (uint32_t)count : (uint32_t)STEPS_AT_ONCE;
        void *items = p->items;
        if (!reserve(r->guard, &items, sizeof *p->items, p->count, some, &p->capacity)) {
            return tit_guard_status(r->guard);
        }
        p->items = items;
        tit_patch *to = p->items + p->count;
        tit_in in = *r->in; /* copies that nothing else points to stay in registers */
        tit_symbols symbols = r->symbols;
        bool inside = true;
        for (uint32_t i = 0; i < some; ++i) {
            left += tit_unpack_signed(tit_symbols_next(&symbols, code, &in, false));
            top += tit_unpack_signed(tit_symbols_next(&symbols, code, &in, false));
            inside = inside && left >= 0 && top >= 0 && left <= most_left && top <= most_top;
            patch.left = (uint32_t)left;
            patch.top = (uint32_t)top;
            to[i] = patch;
        }
        *r->in = in;
        r->symbols.state = symbols.state;
        if (!inside || tit_in_failed(&in)) {
            return TITELLUS_DAMAGED;
        }
        p->count += some;
        count -= some;
    }
    return TITELLUS_OK;
}

static titellus_status read_places(patch_reader *r, tit_patches *p, uint32_t source) {
    const tit_patch_source *s = &p->sources[source];
    const uint64_t count = (uint64_t)next(r, IN_COUNT) + 1U;
    if (count > r->most - p->count) {
        return TITELLUS_DAMAGED;
    }
    int64_t left = 0;
    int64_t top = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (i == 0U) {
            left = next(r, IN_PLACE);
            top = next(r, IN_PLACE);
        } else {
            left += tit_unpack_signed(next(r, IN_STEP));
            top += tit_unpack_signed(next(r, IN_STEP));
        }
        if (left < 0 || top < 0 || left > (int64_t)r->frame->width - s->width ||
            top > (int64_t)r->frame->height - s->height || tit_in_failed(r->in)) {
            return TITELLUS_DAMAGED;
        }
        tit_patch patch = {.left = (uint32_t)left, .top = (uint32_t)top, .source = source};
        const titellus_status status = read_patch_blends(r, p, &patch);
        void *items = p->items;
        if (status != TITELLUS_OK) {
            return status;
        }
        if (!reserve(r->guard, &items, sizeof *p->items, p->count, 1U, &p->capacity)) {
            return tit_guard_status(r->guard);
        }
        p->items = items;
        p->items[p->count++] = patch;
        if (r->steps_only) {
            const titellus_status rest = read_steps(r, p, patch, count - 1U);
            if (rest != TITELLUS_OK) {
                return rest;
            }
            break;
        }
    }
    return tit_guard_spend(r->guard, count) ? TITELLUS_OK : tit_guard_status(r->guard);
}

static titellus_status read_list(patch_reader *r, const tit_frame_header *const *slots, tit_patches *p) {
    const uint32_t sources = next(r, IN_SOURCE_COUNT);
    const uint64_t most = LEAST_SOURCES + (uint64_t)r->frame->width * r->frame->height / 4U;
    if (sources > most) {
        return TITELLUS_DAMAGED;
    }
    r->most = most * PATCHES_PER_SOURCE;
    r->steps_only = has_lone_blend(r);
    for (uint32_t i = 0; i < sources; ++i) {
        void *list = p->sources;
        if (!reserve(r->guard, &list, sizeof *p->sources, i, 1U, &p->source_capacity)) {
            return tit_guard_status(r->guard);
        }
        p->sources = list;
        titellus_status status = read_source(r, slots, &p->sources[i]);
        if (status == TITELLUS_OK) {
            p->source_count = i + 1U;
            status = read_places(r, p, i);
        }
        if (status != TITELLUS_OK) {
            return status;
        }
    }
    return tit_symbols_ended(&r->symbols) ? TITELLUS_OK : TITELLUS_DAMAGED;
}

/* The groups that a patch touches. */
typedef struct group_range {
    uint32_t first_column;
    uint32_t last_column;
    uint32_t first_row;
    uint32_t last_row;
} group_range;

static inline group_range groups_of(const tit_patches *p, const tit_patch *patch, uint32_t log_dim) {
    const tit_patch_source *s = &p->sources[patch->source];
    return (group_range){
        .first_column = patch->left >> log_dim,
        .last_column = (patch->left + s->width - 1U) >> log_dim,
        .first_row = patch->top >> log_dim,
        .last_row = (patch->top + s->height - 1U) >> log_dim,
    };
}

/* Sorts the patches to the groups of the frame, and counts them first. */
static titellus_status sort_to_groups(tit_guard *guard, const tit_frame_header *f, tit_patches *p) {
    const uint32_t groups = tit_frame_groups(f);
    const uint32_t log_dim = (uint32_t)__builtin_ctz(f->group_dim);
    p->first = tit_guard_calloc(guard, (size_t)groups + 2U, sizeof *p->first);
    if (p->first == NULL) {
        return tit_guard_status(guard);
    }
    uint64_t total = 0;
    uint64_t owed = 0;
    for (uint32_t i = 0; i < p->count; ++i) {
        const group_range g = groups_of(p, &p->items[i], log_dim);
        const uint64_t touched = (uint64_t)(g.last_row - g.first_row + 1U) * (g.last_column - g.first_column + 1U);
        total += touched;
        owed += touched;
        if (owed >= SPENT_AT_ONCE) {
            if (total > UINT32_MAX || !tit_guard_spend(guard, owed)) {
                return tit_guard_fail(guard, TITELLUS_TOO_LARGE);
            }
            owed = 0;
        }
        for (uint32_t y = g.first_row; y <= g.last_row; ++y) {
            for (uint32_t x = g.first_column; x <= g.last_column; ++x) {
                p->first[y * f->columns + x + 2U] += 1U;
            }
        }
    }
    if (total > UINT32_MAX || !tit_guard_spend(guard, owed)) {
        return tit_guard_fail(guard, TITELLUS_TOO_LARGE);
    }
    p->touching = tit_guard_alloc(guard, (size_t)total + 1U, sizeof *p->touching);
    if (p->touching == NULL) {
        return tit_guard_status(guard);
    }
    for (uint32_t i = 2; i < groups + 2U; ++i) {
        p->first[i] += p->first[i - 1U];
    }
    for (uint32_t i = 0; i < p->count; ++i) {
        const group_range g = groups_of(p, &p->items[i], log_dim);
        for (uint32_t y = g.first_row; y <= g.last_row; ++y) {
            for (uint32_t x = g.first_column; x <= g.last_column; ++x) {
                p->touching[p->first[y * f->columns + x + 1U]++] = i;
            }
        }
    }
    return TITELLUS_OK;
}

titellus_status tit_patches_read(tit_guard *guard, tit_in *in, const tit_frame_header *frame,
                                 const tit_frame_header *const *slots, uint32_t extras, tit_patches *patches) {
    *patches = (tit_patches){0};
    patch_reader r = {.guard = guard, .in = in, .frame = frame, .extras = extras};
    tit_codes codes;
    titellus_status status = tit_codes_read(guard, in, PATCH_CONTEXTS, &codes);
    if (status != TITELLUS_OK) {
        return status;
    }
    status = tit_symbols_open(guard, &codes, in, 0U, UINT64_MAX, false, &r.symbols);
    if (status == TITELLUS_OK) {
        status = read_list(&r, slots, patches);
    }
    if (status == TITELLUS_OK) {
        status = sort_to_groups(guard, frame, patches);
    }
    tit_symbols_close(guard, &r.symbols);
    tit_codes_close(guard, &codes);
    if (status != TITELLUS_OK) {
        tit_patches_close(guard, patches);
    }
    return status;
}

void tit_patches_close(tit_guard *guard, tit_patches *patches) {
    tit_guard_free(guard, patches->items);
    tit_guard_free(guard, patches->sources);
    tit_guard_free(guard, patches->blends);
    tit_guard_free(guard, patches->first);
    tit_guard_free(guard, patches->touching);
    *patches = (tit_patches){0};
}

/* Products of three such samples fit into 64 bits. */
static bool is_small(int32_t v) {
    return v >= -EXACT_LIMIT && v <= EXACT_LIMIT;
}

/* False when the result is no sample. */
static bool divide(int64_t v, int64_t by, int32_t *result) {
    const int64_t quotient = v / by;
    *result = (int32_t)quotient;
    return v % by == 0 && quotient == *result;
}

static int64_t clamp(int64_t v, int64_t most, bool clamps) {
    return !clamps ? v : (v < 0) ? 0 : (v > most) ? most : v;
}

/* One sample of the picture as it is, and one that is put on it, with the alpha of each. */
typedef struct sample_pair {
    int64_t below;
    int64_t below_alpha;
    int64_t above;
    int64_t above_alpha;
} sample_pair;

/* What a plane is to the alpha that weighs it. */
typedef enum plane_part {
    PART_PLAIN = 0,
    PART_MULTIPLIED, /* its samples have been multiplied by that alpha */
    PART_ALPHA, /* it is that alpha */
} plane_part;

/* Alphas count in parts of full. The mean of both samples is weighted by how much of each one can be seen. */
static bool blend_over(sample_pair s, int64_t full, bool clamps, plane_part part, int32_t *result) {
    const int64_t a = clamp(s.above_alpha, full, clamps);
    const int64_t both = full * full - (full - a) * (full - s.below_alpha);
    if (part == PART_ALPHA) {
        return divide(both, full, result);
    }
    if (part == PART_MULTIPLIED) {
        return divide(s.above * full + s.below * (full - a), full, result);
    }
    if (both <= 0) {
        *result = 0;
        return true;
    }
    return divide(s.above * a * full + s.below * s.below_alpha * (full - a), both, result);
}

static bool add_over(sample_pair s, int64_t full, bool clamps, plane_part part, int32_t *result) {
    if (part == PART_ALPHA) {
        *result = (int32_t)s.below;
        return true;
    }
    return divide(s.below * full + s.above * clamp(s.above_alpha, full, clamps), full, result);
}

static bool blend_sample(const tit_plane_kinds *k, tit_blend b, uint32_t plane, const int32_t *new, const int32_t *old,
                         int32_t *result) {
    const uint32_t alpha = k->colours + b.alpha;
    const bool needs_alpha = b.mode != TIT_BLEND_MULTIPLY;
    const uint32_t scale = needs_alpha ? alpha : plane; /* whose largest sample stands for one */
    const uint32_t depth = (scale < k->colours) ? k->depth : k->extra_depths[scale - k->colours];
    const int64_t full = (INT64_C(1) << depth) - 1;
    if (!is_small(new[plane]) || !is_small(old[plane]) || (needs_alpha && !is_small(new[alpha])) ||
        (needs_alpha && !is_small(old[alpha]))) {
        return false;
    }
    if (!needs_alpha) {
        return divide(old[plane] * clamp(new[plane], full, b.clamps), full, result);
    }
    const sample_pair above = {old[plane], old[alpha], new[plane], new[alpha]};
    const sample_pair under = {new[plane], new[alpha], old[plane], old[alpha]};
    const plane_part part = (plane == alpha)                  ? PART_ALPHA
                            : k->extra_is_multiplied[b.alpha] ? PART_MULTIPLIED
                                                              : PART_PLAIN;
    switch (b.mode) {
    case TIT_BLEND_OVER:
        return blend_over(above, full, b.clamps, part, result);
    case TIT_BLEND_UNDER:
        return blend_over(under, full, b.clamps, part, result);
    case TIT_BLEND_ADD_OVER:
        return add_over(above, full, b.clamps, part, result);
    default:
        return add_over(under, full, b.clamps, part, result);
    }
}

/* What a mode comes to when the picture has no alpha. */
static tit_blend without_alpha(tit_blend b) {
    if (b.mode == TIT_BLEND_OVER || b.mode == TIT_BLEND_UNDER) {
        b.mode = TIT_BLEND_REPLACE;
    } else if (b.mode == TIT_BLEND_ADD_OVER || b.mode == TIT_BLEND_ADD_UNDER) {
        b.mode = TIT_BLEND_ADD;
    }
    return b;
}

static bool is_simple(tit_blend b) {
    return b.mode == TIT_BLEND_REPLACE || b.mode == TIT_BLEND_ADD || b.mode == TIT_BLEND_KEEP;
}

/* False when a sum is too large. */
static bool blend_simple_row(tit_blend b, const int32_t *from, int32_t *onto, uint32_t width) {
    int32_t wrapped = 0; /* negative when a sum differs in its sign from both its parts */
    if (b.mode == TIT_BLEND_REPLACE) {
        memcpy(onto, from, width * sizeof *onto);
    } else if (b.mode == TIT_BLEND_ADD) {
        for (uint32_t x = 0; x < width; ++x) {
            const int32_t sum = (int32_t)((uint32_t)onto[x] + (uint32_t)from[x]);
            wrapped |= (sum ^ onto[x]) & (sum ^ from[x]);
            onto[x] = sum;
        }
    }
    return wrapped >= 0;
}

bool tit_blend_row(const tit_plane_kinds *kinds, const tit_blend *blends, const int32_t *const *from,
                   int32_t *const *onto, uint32_t width) {
    const uint32_t planes = kinds->colours + kinds->extras;
    tit_blend modes[PLANES];
    modes[0] = blends[0];
    bool all_simple = true;
    for (uint32_t i = 0; i < planes; ++i) {
        modes[i] = (i < kinds->colours) ? blends[0] : blends[i - kinds->colours + 1U];
        modes[i] = (kinds->alpha == TIT_NO_ALPHA) ? without_alpha(modes[i]) : modes[i];
        all_simple = all_simple && is_simple(modes[i]);
    }
    /* Blending the colours also gives the alpha that belongs to them. */
    if (modes[0].mode == TIT_BLEND_OVER || modes[0].mode == TIT_BLEND_UNDER) {
        modes[kinds->colours + modes[0].alpha] = modes[0];
    }
    if (all_simple) {
        bool ok = true;
        for (uint32_t i = 0; i < planes; ++i) {
            ok = blend_simple_row(modes[i], from[i], onto[i], width) && ok;
        }
        return ok;
    }
    for (uint32_t x = 0; x < width; ++x) {
        int32_t old[PLANES];
        int32_t new[PLANES];
        for (uint32_t i = 0; i < planes; ++i) {
            old[i] = onto[i][x];
            new[i] = from[i][x];
        }
        for (uint32_t i = 0; i < planes; ++i) {
            if (is_simple(modes[i]) ? !blend_simple_row(modes[i], &new[i], &onto[i][x], 1U)
                                    : !blend_sample(kinds, modes[i], i, new, old, &onto[i][x])) {
                return false;
            }
        }
    }
    return true;
}
