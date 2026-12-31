#include "learned.h"

#include <string.h>

#include "colours.h"
#include "learned_samples.h"
#include "learned_tree.h"
#include "memory.h"
#include "palette.h"
#include "sort.h"
#include "symbols.h"

enum {
    MOST_PIXELS = 1 << 14,
    MOST_SIDE = TIT_MAX_GROUP_DIM, /* so that one group holds all */
    MOST_CHANNELS = 4,
    CLEARLY_FEW = 16, /* colours that are always better as a palette, */
    PIXELS_OF_FEW = 16, /* and so they are when there are so many pixels to each */
    CLEARLY_MANY = 512, /* colours, from which on a palette is too large */
    PIXELS_OF_MANY = 4, /* unless there are so many pixels to each */
    COLOUR_KINDS = 7,
    LUMA = 6, /* the kind with a light channel and two of colour */
    NUMBER_BITS = 16, /* of a colour's number behind its key */
};

/* How numbers may become tokens. Each code has the way that makes the fewest bits of its numbers. */
static const tit_uint_config configs[] = {
    {0U, 0U, 0U}, {2U, 0U, 0U}, {3U, 1U, 0U}, {4U, 1U, 0U}, {4U, 2U, 0U}, {4U, 1U, 2U}, {5U, 2U, 0U}, {7U, 0U, 0U},
};
enum { CONFIGS = sizeof configs / sizeof *configs };

/* The transforms of the format that are tried: the remainder by COLOUR_KINDS says how, the rest which is first. */
static const uint8_t colour_types[] = {0, 2, 3, 5, 6, 8, 10, 27};

/* A picture as the planes of one stream, behind the transform that they come from. */
typedef struct planes {
    tit_learned_plane items[1 + MOST_CHANNELS];
    uint32_t count;
    uint32_t colours; /* of the palette in the first plane, or 0 */
    uint32_t channels;
    uint32_t type; /* of the transform, without a palette */
} planes;

bool tit_is_for_learning(uint32_t width, uint32_t height) {
    return width <= MOST_SIDE && height <= MOST_SIDE && width * height <= MOST_PIXELS;
}

static bool open_plane(planes *p, uint32_t width, uint32_t height) {
    tit_learned_plane *plane = &p->items[p->count++];
    *plane = (tit_learned_plane){.width = width, .height = height};
    plane->samples = tit_new((size_t)width * height * sizeof *plane->samples);
    return plane->samples != NULL;
}

static void close_planes(planes *p) {
    for (uint32_t i = 0; i < p->count; ++i) {
        tit_drop(p->items[i].samples);
    }
    *p = (planes){0};
}

static int32_t channel_of(uint32_t pixel, uint32_t channel) {
    return (int32_t)(pixel >> (8U * channel) & 0xFFU);
}

/* Fills three planes with what a transform makes of the colours. */
static void turn(const uint32_t *pixels, uint32_t count, uint32_t type, tit_learned_plane *to) {
    const uint32_t kind = type % COLOUR_KINDS;
    const uint32_t order = type / COLOUR_KINDS;
    const uint32_t second = (order + 1U + order / 3U) % 3U;
    const uint32_t third = (order + 2U - order / 3U) % 3U;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t a = channel_of(pixels[i], order % 3U);
        const int32_t b = channel_of(pixels[i], second);
        const int32_t c = channel_of(pixels[i], third);
        int32_t out[3] = {a, b, ((kind & 1U) != 0U) ? c - a : c};
        if (kind == LUMA) {
            out[1] = a - c;
            const int32_t middle = c + (out[1] >> 1);
            out[2] = b - middle;
            out[0] = middle + (out[2] >> 1);
        } else if (kind >= 4U) {
            out[1] = b - ((a + c) >> 1);
        } else if (kind >= 2U) {
            out[1] = b - a;
        }
        for (uint32_t k = 0; k < 3U; ++k) {
            to[k].samples[i] = out[k];
        }
    }
}

static int32_t clamped_gradient(int32_t left, int32_t up, int32_t up_left) {
    const int32_t low = (left < up) ? left : up;
    const int32_t high = (left < up) ? up : left;
    return (up_left >= high) ? low : (up_left <= low) ? high : left + up - up_left;
}

/* What the gradient leaves of the first three planes, about. */
static float price(const planes *p) {
    float bits = 0.0F;
    for (uint32_t k = 0; k < 3U; ++k) {
        const uint32_t width = p->items[k].width;
        uint32_t counts[TIT_LEARNED_TOKENS] = {0};
        for (uint32_t y = 1; y < p->items[k].height; ++y) {
            const int32_t *row = p->items[k].samples + (size_t)y * width;
            const int32_t *up = row - width;
            for (uint32_t x = 1; x < width; ++x) {
                const int32_t off = row[x] - clamped_gradient(row[x - 1U], up[x], up[x - 1U]);
                counts[tit_tokenize(tit_learned_config, tit_pack_signed(off)).token] += 1U;
            }
        }
        for (uint32_t t = 1U << tit_learned_config.split; t < TIT_LEARNED_TOKENS; ++t) {
            bits += (float)(counts[t] * tit_learned_extra_bits(t));
        }
        bits += tit_counts_cost(counts, TIT_LEARNED_TOKENS);
    }
    return bits;
}

/* The channels as they are best told from their neighbours. */
static bool make_channels(planes *p, const uint32_t *pixels, uint32_t width, uint32_t height) {
    const uint32_t count = width * height;
    for (uint32_t c = 0; c < p->channels; ++c) {
        if (!open_plane(p, width, height)) {
            return false;
        }
    }
    float least = 0.0F;
    for (uint32_t i = 0; i < sizeof colour_types; ++i) {
        turn(pixels, count, colour_types[i], p->items);
        const float bits = price(p);
        if (i == 0U || bits < least) {
            least = bits;
            p->type = colour_types[i];
        }
    }
    turn(pixels, count, p->type, p->items);
    for (uint32_t i = 0; p->channels > 3U && i < count; ++i) {
        p->items[3].samples[i] = channel_of(pixels[i], 3U);
    }
    return true;
}

/* A palette, sorted by alpha, green, red and blue, and the places of the pixels in it. */
static bool make_places(planes *p, const uint32_t *pixels, uint32_t width, uint32_t height, tit_colours *colours) {
    const uint32_t count = colours->count;
    uint64_t *keys = tit_new(2U * (size_t)count * sizeof *keys);
    uint32_t *place_of = tit_new(count * sizeof *place_of);
    bool ok = open_plane(p, count, p->channels) && open_plane(p, width, height) && keys != NULL && place_of != NULL;
    for (uint32_t i = 0; ok && i < count; ++i) {
        const uint32_t v = colours->values[i];
        const uint32_t key = (v & 0xFF000000U) | (v & 0xFF00U) << 8U | (v & 0xFFU) << 8U | (v >> 16U & 0xFFU);
        keys[i] = (uint64_t)key << NUMBER_BITS | i;
    }
    if (ok) {
        tit_sort_keys(keys, keys + count, count, NUMBER_BITS, NUMBER_BITS + 32U);
    }
    for (uint32_t k = 0; ok && k < count; ++k) {
        const uint32_t i = (uint32_t)(keys[k] & ((1U << NUMBER_BITS) - 1U));
        place_of[i] = k;
        for (uint32_t c = 0; c < p->channels; ++c) {
            p->items[0].samples[(size_t)c * count + k] = channel_of(colours->values[i], c);
        }
    }
    for (uint32_t i = 0; ok && i < width * height; ++i) {
        p->items[1].samples[i] = (int32_t)place_of[tit_colours_find(colours, pixels[i])];
    }
    p->items[0].is_palette = true;
    p->colours = count;
    tit_drop(keys);
    tit_drop(place_of);
    return ok;
}

static tit_learned_tree *learn(const planes *p) {
    tit_learned_samples samples;
    tit_learned_tree *tree = NULL;
    if (tit_learned_collect(&samples, p->items, p->count)) {
        tree = tit_learned_grow(&samples);
    }
    tit_learned_close(&samples);
    return tree;
}

static void put_front(tit_bits *out, const planes *p) {
    if (p->colours > 0U) {
        tit_put_palette_header(out, p->colours, p->channels);
        return;
    }
    static const tit_u32 type_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    tit_put(out, 1U | 1U << 1U | 1U << 2U, 4U); /* the shared tree, default weights, one transform */
    tit_put(out, 0U, 2U + 5U); /* of colours, from the first channel */
    tit_put_u32(out, &type_field, p->type);
}

/* Chooses a config for each code; codes only say which code each leaf has. False when memory runs out. */
static bool choose_configs(tit_uint_config *chosen, const tit_codes *codes, const tit_learned_tree *tree,
                           uint32_t count) {
    float least[TIT_MAX_CONTEXTS];
    tit_counts *counts = tit_new(sizeof *counts);
    for (uint32_t i = 0; counts != NULL && i < CONFIGS; ++i) {
        uint64_t extra[TIT_MAX_CONTEXTS] = {0};
        memset(counts, 0, codes->count * sizeof counts->of[0]);
        for (uint32_t k = 0; k < count; ++k) {
            const uint8_t code = codes->map[tree->contexts[k]];
            const tit_token t = tit_tokenize(configs[i], tree->numbers[k]);
            counts->of[code][t.token] += 1U;
            extra[code] += t.extra_bits;
        }
        for (uint32_t code = 0; code < codes->count; ++code) {
            const float bits = tit_counts_cost(counts->of[code], TIT_TOKENS) + (float)extra[code];
            if (i == 0U || bits < least[code]) {
                least[code] = bits;
                chosen[code] = configs[i];
            }
        }
    }
    const bool ok = counts != NULL;
    tit_drop(counts);
    return ok;
}

/* What is written of all numbers. */
typedef struct stream {
    tit_counts counts;
    tit_symbols symbols;
    tit_codes codes;
    tit_uint_config configs[TIT_MAX_CONTEXTS]; /* of each code */
} stream;

static bool make_stream(stream *s, const tit_learned_tree *tree, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        s->counts.of[tree->contexts[i]][tit_tokenize(tit_learned_config, tree->numbers[i]).token] += 1U;
    }
    if (!tit_symbols_reserve(&s->symbols, count) || !tit_group_contexts(&s->codes, &s->counts, tree->leaves, false) ||
        !choose_configs(s->configs, &s->codes, tree, count)) {
        return false;
    }
    memset(&s->counts, 0, sizeof s->counts);
    s->symbols.counts = &s->counts;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t context = tree->contexts[i];
        tit_push(&s->symbols, context, s->configs[s->codes.map[context]], tree->numbers[i]);
    }
    return true;
}

/* The one section, which holds the tree, the codes and all numbers. */
static bool put_section(tit_bits *out, tit_pool *pool, const planes *p, const tit_learned_tree *tree) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < p->count; ++i) {
        count += p->items[i].width * p->items[i].height;
    }
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    uint8_t *map = tit_new(TIT_TREE_LEAVES + 1U);
    stream *s = tit_new_zeroed(1, sizeof *s);
    uint32_t leaves = 0;
    bool ok = scratch != NULL && map != NULL && s != NULL && make_stream(s, tree, count) && tit_bits_reserve(out, 64U);
    if (ok) {
        tit_put(out, 1U | 1U << 1U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, &tree->tree, map, &leaves, scratch);
    }
    if (ok) {
        for (uint32_t i = 0; i < leaves; ++i) {
            map[i] = s->codes.map[map[i]];
        }
        const tit_stream_kind kind = {.map = map, .contexts = leaves, .configs = s->configs};
        ok =
            tit_put_codes(out, pool, &s->codes, &s->counts, tree->leaves, &kind, scratch) && tit_bits_reserve(out, 64U);
    }
    if (ok) {
        put_front(out, p);
        ok = tit_put_symbols(out, &s->codes, &s->symbols);
        tit_align(out);
    }
    if (s != NULL) {
        tit_free_codes(&s->codes);
        tit_drop(s->symbols.items);
    }
    tit_drop(s);
    tit_drop(map);
    tit_drop(scratch);
    return ok;
}

/* Learns a tree for a way to see the picture, and keeps it if it takes less than the one before. */
static bool keep_better(planes *best, tit_learned_tree **best_tree, planes *p, bool is_made) {
    tit_learned_tree *tree = is_made ? learn(p) : NULL;
    const bool ok = tree != NULL;
    if (ok && (*best_tree == NULL || tree->bits < (*best_tree)->bits)) {
        const planes other = *best;
        tit_learned_tree *other_tree = *best_tree;
        *best = *p;
        *best_tree = tree;
        *p = other;
        tree = other_tree;
    }
    close_planes(p);
    tit_learned_tree_close(tree);
    return ok;
}

static bool load(const tit_view *view, uint32_t *pixels, tit_colours *colours) {
    for (uint32_t y = 0; y < view->height; ++y) {
        uint32_t *row = pixels + (size_t)y * view->width;
        tit_load_pixels(view, 0U, y, view->width, row);
        for (uint32_t x = 0; x < view->width; ++x) {
            if (tit_colours_add(colours, row[x], 1U) == UINT32_MAX) {
                return false;
            }
        }
    }
    return true;
}

/*
 * Whether much of the picture came before in it, but for flat stretches and what goes on from the row above. A tree
 * tells such pixels one by one, and other ways copy them. False when memory runs out.
 */
static bool find_repeats(const uint32_t *pixels, uint32_t width, uint32_t height, bool *repeats) {
    enum { STRETCH = 6, SLOT_BITS = 14 };
    static const uint32_t mix[STRETCH] = {0x9E3779B1U, 0x85EBCA77U, 0xC2B2AE3DU, 0x27D4EB2FU, 0x165667B1U, 0x2545F491U};
    uint32_t *seen = tit_new_zeroed(1U << SLOT_BITS, sizeof *seen);
    uint32_t stretches = 0;
    uint32_t known = 0;
    for (uint32_t y = 0; seen != NULL && y < height; ++y) {
        const uint32_t *row = pixels + (size_t)y * width;
        for (uint32_t x = 0; x + STRETCH <= width; ++x) {
            if (memcmp(row + x, row + x + 1U, (STRETCH - 1U) * sizeof *row) == 0 ||
                (y > 0U && memcmp(row + x, row + x - width, STRETCH * sizeof *row) == 0)) {
                continue;
            }
            uint32_t hash = 0;
            for (uint32_t i = 0; i < STRETCH; ++i) {
                hash = (hash << 5U | hash >> 27U) ^ row[x + i] * mix[i];
            }
            hash = (hash ^ hash >> 15U) * mix[0];
            uint32_t *slot = &seen[hash >> (32U - SLOT_BITS)];
            known += (*slot == (hash | 1U)) ? 1U : 0U;
            stretches += 1U;
            *slot = hash | 1U;
        }
    }
    tit_drop(seen);
    *repeats = known * 2U > stretches;
    return seen != NULL;
}

bool tit_add_learned(tit_file *file, tit_pool *pool, const tit_view *view, const tit_frame *frame, bool *repeats) {
    const uint32_t area = view->width * view->height;
    planes best = {0};
    tit_learned_tree *tree = NULL;
    tit_colours colours;
    uint32_t *pixels = tit_new(area * sizeof *pixels);
    bool ok = tit_colours_open(&colours) && pixels != NULL && load(view, pixels, &colours) &&
              find_repeats(pixels, view->width, view->height, repeats);
    const bool is_few = ok && (colours.count <= CLEARLY_FEW || colours.count <= area / PIXELS_OF_FEW);
    if (ok && (colours.count <= CLEARLY_MANY || colours.count <= area / PIXELS_OF_MANY)) {
        planes p = {.channels = tit_frame_channels(frame)};
        const bool is_made = make_places(&p, pixels, view->width, view->height, &colours);
        ok = keep_better(&best, &tree, &p, is_made);
    }
    if (ok && !is_few) {
        planes p = {.channels = tit_frame_channels(frame)};
        const bool is_made = make_channels(&p, pixels, view->width, view->height);
        ok = keep_better(&best, &tree, &p, is_made);
    }
    tit_bits section = {0};
    ok = ok && put_section(&section, pool, &best, tree);
    if (ok) {
        const tit_section group = {section.data, section.len};
        tit_frame whole = *frame;
        whole.group_dim = MOST_SIDE;
        whole.groups = &group;
        ok = tit_add_frame(file, &whole);
    }
    close_planes(&best);
    tit_learned_tree_close(tree);
    tit_colours_close(&colours);
    tit_drop(pixels);
    return ok;
}
