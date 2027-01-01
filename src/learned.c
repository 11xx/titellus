#include "learned.h"

#include <string.h>

#include "colour_transform.h"
#include "colours.h"
#include "learned_codes.h"
#include "learned_walk.h"
#include "memory.h"
#include "palette.h"
#include "sort.h"

enum {
    MOST_PIXELS = 1 << 14,
    MOST_SIDE = TIT_MAX_GROUP_DIM, /* so that one group holds all */
    MOST_CHANNELS = 4,
    CLEARLY_FEW = 16, /* colours that are always better as a palette, */
    PIXELS_OF_FEW = 16, /* and so they are when there are so many pixels to each */
    CLEARLY_MANY = 512, /* colours, from which on a palette is too large */
    PIXELS_OF_MANY = 4, /* unless there are so many pixels to each */
    NUMBER_BITS = 16, /* of a colour's number behind its key */
    MOST_SAMPLES = 1 << 15, /* to learn from */
};
static const float PALETTE_BITS = 7.0F; /* for each channel of a colour */
/* The questions that may be asked: those left out save nothing here, and each takes time to try. */
static const uint32_t asked = 1U << TIT_ROW | 1U << TIT_UP | 1U << TIT_LEFT | 1U << TIT_GRADIENT |
                              1U << TIT_LEFT_SLOPE | 1U << TIT_UP_SLOPE | 1U << TIT_RIGHT_SLOPE |
                              1U << TIT_UPPER_SLOPE | 1U << TIT_OUTER_SLOPE | 1U << (TIT_BEFORE + 1) |
                              1U << (TIT_BEFORE + 2);

/* A picture as the planes of one stream, behind the transform that they come from. */
typedef struct planes {
    tit_learned_plane items[1 + MOST_CHANNELS];
    int16_t *samples[1 + MOST_CHANNELS];
    uint32_t count;
    uint32_t colours; /* of the palette in the first plane, or 0 */
    uint32_t channels;
    uint32_t type; /* of the transform, without a palette */
    float bits; /* that the planes take, by a first look */
} planes;

bool tit_is_for_learning(uint32_t width, uint32_t height) {
    return width <= MOST_SIDE && height <= MOST_SIDE && width * height <= MOST_PIXELS;
}

static bool open_plane(planes *p, uint32_t width, uint32_t height) {
    int16_t *samples = tit_new((size_t)width * height * sizeof *samples);
    const tit_learned_plane *before = (p->count > 0U) ? &p->items[p->count - 1U] : NULL;
    p->items[p->count] = (tit_learned_plane){
        .samples = samples,
        .width = width,
        .height = height,
        .channel = p->count,
        .has_before = before != NULL && !before->is_palette,
    };
    p->samples[p->count++] = samples;
    return samples != NULL;
}

static void close_planes(planes *p) {
    for (uint32_t i = 0; i < p->count; ++i) {
        tit_drop(p->samples[i]);
    }
    *p = (planes){0};
}

/* The channels as they are best told from their neighbours. */
static bool make_channels(planes *p, const uint32_t *pixels, uint32_t width, uint32_t height) {
    const uint32_t count = width * height;
    for (uint32_t c = 0; c < p->channels; ++c) {
        if (!open_plane(p, width, height)) {
            return false;
        }
    }
    if (!tit_choose_transform(pixels, width, height, p->samples, &p->type, &p->bits)) {
        return false;
    }
    tit_transform_colours(pixels, count, p->type, false, p->samples);
    for (uint32_t i = 0; p->channels > 3U && i < count; ++i) {
        p->samples[3][i] = (int16_t)(pixels[i] >> 24U);
    }
    p->bits += (p->channels > 3U) ? tit_price_plane(p->samples[3], width, height, 1U) : 0.0F;
    return true;
}

/* A palette, sorted by alpha, green, red and blue, and the places of the pixels in it. */
static bool make_places(planes *p, const uint32_t *pixels, uint32_t width, uint32_t height, tit_colours *colours) {
    const uint32_t count = colours->count;
    uint64_t *keys = tit_new(2U * (size_t)count * sizeof *keys);
    uint32_t *place_of = tit_new(count * sizeof *place_of);
    bool ok = open_plane(p, count, p->channels);
    p->items[0].is_palette = true;
    ok = ok && open_plane(p, width, height) && keys != NULL && place_of != NULL;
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
            p->samples[0][(size_t)c * count + k] = (int16_t)(colours->values[i] >> (8U * c) & 0xFFU);
        }
    }
    for (uint32_t i = 0; ok && i < width * height; ++i) {
        p->samples[1][i] = (int16_t)place_of[tit_colours_find(colours, pixels[i])];
    }
    p->colours = count;
    p->bits = (float)count * (float)p->channels * PALETTE_BITS;
    p->bits += ok ? tit_price_plane(p->samples[1], width, height, 1U) : 0.0F;
    tit_drop(keys);
    tit_drop(place_of);
    return ok;
}

/* One of the rows that begin with this one. All lie without order, so that they do not miss what repeats. */
static uint32_t choose_row(const tit_learned_plane *p, uint32_t first, uint32_t step) {
    const uint32_t random = ((first + 1U) * 0x9E3779B1U ^ (p->channel + 1U) * 0x85EBCA77U) >> 16U;
    const uint32_t left = (p->height - first < step) ? p->height - first : step;
    return first + random % left;
}

/* Grows a tree from about as many samples as there is time for, with a branch of its own for each plane. */
static tit_learned_tree *learn(const planes *p, tit_pool *pool) {
    uint32_t widest = 0;
    uint32_t all = 0;
    for (uint32_t i = 0; i < p->count; ++i) {
        all += p->items[i].width * p->items[i].height;
        widest = (p->items[i].width > widest) ? p->items[i].width : widest;
    }
    const uint32_t step = (all + MOST_SAMPLES - 1U) / MOST_SAMPLES;
    tit_learned_samples parts[TIT_LEARNED_PARTS];
    memset(parts, 0, sizeof parts);
    tit_learned_look *look = tit_learned_open_look(widest, asked, (1U << TIT_LEARNED_PREDICTORS) - 1U);
    bool ok = look != NULL;
    for (uint32_t i = 0; ok && i < p->count; ++i) {
        const tit_learned_plane *plane = &p->items[i];
        const uint32_t own = (i == 0U && p->colours > 0U) ? 1U : step; /* a palette is looked at whole */
        const uint32_t count = (plane->height + own - 1U) / own * plane->width;
        ok = tit_learned_open(&parts[i], count, (uint64_t)plane->width * plane->height, asked, false);
        for (uint32_t y = 0, at = 0; ok && y < plane->height; y += own, at += plane->width) {
            const tit_learned_stretch row = {.plane = plane, .y = choose_row(plane, y, own), .count = plane->width};
            tit_learned_take(&parts[i], look, &row, at);
        }
        ok = ok && tit_learned_cut(&parts[i]);
    }
    tit_learned_tree *tree = ok ? tit_learned_grow(parts, p->count, TIT_LEARNED_LEAVES, pool) : NULL;
    tit_learned_close_look(look);
    for (uint32_t i = 0; i < p->count; ++i) {
        tit_learned_close(&parts[i]);
    }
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

/* All numbers of the planes, and the leaf that each is written in. */
typedef struct numbered {
    uint32_t count;
    uint8_t *leaves;
    uint16_t *numbers;
} numbered;

/* Each plane is walked with the branch of the tree that is for it. */
static bool number_planes(numbered *n, const planes *p, const tit_learned_tree *tree) {
    for (uint32_t i = 0; i < p->count; ++i) {
        n->count += p->items[i].width * p->items[i].height;
    }
    n->leaves = tit_new(n->count);
    n->numbers = tit_new(n->count * sizeof *n->numbers);
    bool ok = n->leaves != NULL && n->numbers != NULL;
    for (uint32_t i = 0, at = 0; ok && i < p->count; ++i) {
        const tit_learned_plane *plane = &p->items[i];
        const uint32_t count = plane->width * plane->height;
        uint8_t *leaves = n->leaves + at;
        tit_learned_walk *walk = tit_learned_open_walk(&tree->tree, tree->roots[i], plane->width, false);
        ok = walk != NULL;
        if (ok) {
            tit_learned_walk_plane(walk, plane, leaves, n->numbers + at);
        }
        tit_learned_close_walk(walk);
        at += count;
    }
    return ok;
}

static bool make_codes(tit_learned_codes *codes, const numbered *n, const planes *p, const tit_learned_tree *tree) {
    tit_kind_counts *counts = tit_new_zeroed(tree->leaves, sizeof *counts);
    for (uint32_t i = 0, at = 0; counts != NULL && i < p->count; ++i) {
        const uint32_t end = at + p->items[i].width * p->items[i].height;
        for (; at < end; ++at) {
            counts[tree->first[i] + n->leaves[at]][tit_number_kind(n->numbers[at])] += 1U;
        }
    }
    const bool ok = counts != NULL && tit_learned_make_codes(codes, counts, tree->leaves);
    tit_drop(counts);
    return ok;
}

/* The one section, which holds the tree, the codes and all numbers. */
static bool put_section(tit_bits *out, tit_pool *pool, const planes *p, tit_learned_tree *tree) {
    numbered n = {0};
    tit_symbols symbols = {0};
    tit_learned_codes *codes = tit_new_zeroed(1, sizeof *codes);
    bool ok = codes != NULL && number_planes(&n, p, tree) && make_codes(codes, &n, p, tree) &&
              tit_symbols_reserve(&symbols, n.count) && tit_learned_put_front(out, pool, tree, p->count, codes) &&
              tit_bits_reserve(out, 64U);
    if (ok) {
        for (uint32_t i = 0; i < p->count; ++i) {
            const size_t count = (size_t)p->items[i].width * p->items[i].height;
            tit_learned_list_symbols(codes, tree->first[i], n.leaves + symbols.count, n.numbers + symbols.count, count,
                                     symbols.items + symbols.count);
            symbols.count += count;
        }
        put_front(out, p);
        ok = tit_put_symbols(out, &codes->codes, &symbols);
        tit_align(out);
    }
    tit_learned_free_codes(codes);
    tit_drop(symbols.items);
    tit_drop(n.leaves);
    tit_drop(n.numbers);
    tit_drop(codes);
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
    static const uint32_t mix = 0x9E3779B1U;
    const uint32_t leaving = mix * mix * mix * mix * mix; /* what the first pixel of a stretch counts */
    uint32_t *seen = tit_new_zeroed(1U << SLOT_BITS, sizeof *seen);
    uint32_t stretches = 0;
    uint32_t known = 0;
    for (uint32_t y = 0; seen != NULL && y < height; ++y) {
        const uint32_t *row = pixels + (size_t)y * width;
        const uint32_t *above = (y > 0U) ? row - width : row;
        uint32_t sum = 0; /* of a stretch, each pixel of which counts mix times as much as the next */
        uint32_t even = 0; /* pixels up to this one that are all alike, */
        uint32_t known_above = 0; /* and that are like those above */
        for (uint32_t x = 0; x < width; ++x) {
            sum = (sum - ((x >= STRETCH) ? row[x - STRETCH] * leaving : 0U)) * mix + row[x];
            even = (x > 0U && row[x] == row[x - 1U]) ? even + 1U : 1U;
            known_above = (y > 0U && row[x] == above[x]) ? known_above + 1U : 0U;
            if (x + 1U < STRETCH || even >= STRETCH || known_above >= STRETCH) {
                continue;
            }
            const uint32_t hash = (sum ^ sum >> 15U) * mix;
            uint32_t *slot = &seen[hash >> (32U - SLOT_BITS)];
            known += (*slot == (hash | 1U)) ? 1U : 0U;
            stretches += 1U;
            *slot = hash | 1U;
        }
    }
    tit_drop(seen);
    *repeats = known * 3U > stretches * 2U;
    return seen != NULL;
}

/*
 * Makes the planes that the picture is written as: a palette and places in it, or channels. Where the number of colours
 * leaves it open, both are made, and a first look at them decides.
 */
static bool make_planes(planes *p, const uint32_t *pixels, const tit_view *view, tit_colours *colours) {
    const uint32_t area = view->width * view->height;
    const bool is_few = colours->count <= CLEARLY_FEW || colours->count <= area / PIXELS_OF_FEW;
    const bool is_many = colours->count > CLEARLY_MANY && colours->count > area / PIXELS_OF_MANY;
    planes other = {.channels = p->channels};
    bool ok = is_few || make_channels(p, pixels, view->width, view->height);
    if (ok && !is_many) {
        ok = make_places(&other, pixels, view->width, view->height, colours);
        if (is_few || other.bits < p->bits) {
            const planes channels = *p;
            *p = other;
            other = channels;
        }
    }
    close_planes(&other);
    return ok;
}

bool tit_add_learned(tit_file *file, tit_pool *pool, const tit_view *view, const tit_frame *frame, bool *repeats) {
    planes p = {.channels = tit_frame_channels(frame)};
    tit_colours colours;
    uint32_t *pixels = tit_new((size_t)view->width * view->height * sizeof *pixels);
    const bool is_made = tit_colours_open(&colours) && pixels != NULL && load(view, pixels, &colours) &&
                         find_repeats(pixels, view->width, view->height, repeats) &&
                         make_planes(&p, pixels, view, &colours);
    tit_learned_tree *tree = is_made ? learn(&p, pool) : NULL;
    tit_bits section = {0};
    bool ok = tree != NULL && put_section(&section, pool, &p, tree);
    if (ok) {
        const tit_section group = {section.data, section.len};
        tit_frame whole = *frame;
        whole.group_dim = MOST_SIDE;
        whole.groups = &group;
        ok = tit_add_frame(file, &whole);
    }
    close_planes(&p);
    tit_learned_tree_close(tree);
    tit_colours_close(&colours);
    tit_drop(pixels);
    return ok;
}
