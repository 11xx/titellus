#include "record_sums.h"

#include <stdlib.h>

#include "memory.h"
#include "record_list.h"
#include "tree.h"

enum {
    CHANNELS = 3,
    SAMPLED_ROWS = 16, /* of a box, about, and each with the one above it */
    SIZES = 1024, /* of the differences between two differences of samples, without their sign */
    MOST_ROUNDS = 3, /* a difference of 255 is 127 and 127 and 1 */
    LEAST_SHARE = 16, /* of the price that has to be saved */
    FILM_PRICE = 16, /* quarters of a bit for a pixel, from which on there is no order in the differences */
    LEAST_SAVED_BYTES = 4096, /* else it is not worth the look that the writer takes at a page */
};

static int32_t channel_of(uint32_t pixel, uint32_t channel) {
    return (int32_t)(pixel >> (8U * channel) & 255U);
}

/* A pixel with green, and red and blue less green, each with room for its sign. */
typedef struct colour {
    int32_t channels[CHANNELS];
} colour;

static colour apart(int32_t red, int32_t green, int32_t blue) {
    return (colour){{green, red - green, blue - green}};
}

static colour colour_of(uint32_t pixel) {
    return apart(channel_of(pixel, 0U), channel_of(pixel, 1U), channel_of(pixel, 2U));
}

static colour difference_of(uint32_t now, uint32_t before) {
    return apart(channel_of(now, 0U) - channel_of(before, 0U), channel_of(now, 1U) - channel_of(before, 1U),
                 channel_of(now, 2U) - channel_of(before, 2U));
}

static int32_t gradient(int32_t up, int32_t left, int32_t corner) {
    const int32_t low = (up < left) ? up : left;
    const int32_t high = (up < left) ? left : up;
    return (corner < low) ? high : (corner > high) ? low : up + left - corner;
}

/* About the bits that a pixel takes behind its neighbours, in quarters. */
static uint32_t price(const uint8_t *sizes, const colour *here, const colour *up, const colour *left,
                      const colour *corner) {
    uint32_t sum = 0;
    for (uint32_t c = 0; c < CHANNELS; ++c) {
        sum +=
            sizes[abs(here->channels[c] - gradient(up->channels[c], left->channels[c], corner->channels[c])) % SIZES];
    }
    return sum;
}

static void fill_sizes(uint8_t *sizes) {
    sizes[0] = 1U;
    for (uint32_t i = 1; i < SIZES; ++i) {
        const uint32_t v = i * 2U + 1U;
        const uint32_t n = 31U - (uint32_t)__builtin_clz(v);
        sizes[i] = (uint8_t)(n * 4U + (v << 2U >> n & 3U));
    }
}

tit_sum_kind tit_judge_sum(const uint32_t *now, const uint32_t *before, uint32_t width, titellus_rectangle box) {
    uint8_t sizes[SIZES];
    uint64_t as_picture = 0;
    uint64_t as_sum = 0;
    uint32_t rows = 0;
    const uint32_t step = 1U + box.height / SAMPLED_ROWS;
    fill_sizes(sizes);
    for (uint32_t y = 1U + step / 2U; y < box.height; y += step) {
        const size_t at = (size_t)(box.top + y) * width + box.left;
        const uint32_t *n = now + at;
        const uint32_t *b = before + at;
        const uint32_t *n_up = n - width;
        const uint32_t *b_up = b - width;
        colour left = colour_of(n[0]);
        colour corner = colour_of(n_up[0]);
        colour sum_left = difference_of(n[0], b[0]);
        colour sum_corner = difference_of(n_up[0], b_up[0]);
        rows += 1U;
        for (uint32_t x = 1; x < box.width; ++x) {
            const colour here = colour_of(n[x]);
            const colour up = colour_of(n_up[x]);
            const colour sum_here = difference_of(n[x], b[x]);
            const colour sum_up = difference_of(n_up[x], b_up[x]);
            as_picture += price(sizes, &here, &up, &left, &corner);
            as_sum += price(sizes, &sum_here, &sum_up, &sum_left, &sum_corner);
            left = here;
            corner = up;
            sum_left = sum_here;
            sum_corner = sum_up;
        }
    }
    const uint64_t saved = (as_picture > as_sum) ? as_picture - as_sum : 0U;
    if (rows == 0U || saved <= as_picture / LEAST_SHARE || saved / 32U * box.height / rows <= LEAST_SAVED_BYTES) {
        return TIT_SUM_WORSE;
    }
    return (as_sum / (rows * (uint64_t)box.width) < FILM_PRICE) ? TIT_SUM_DRAWN : TIT_SUM_FILMED;
}

/* The part of a difference that is left for a round. */
static int32_t part_of(int32_t difference, uint32_t round, int32_t *left) {
    int32_t part = 0;
    for (uint32_t i = 0; i <= round; ++i) {
        part = (difference < -TIT_SUM_MIDDLE)   ? -TIT_SUM_MIDDLE
               : (difference >= TIT_SUM_MIDDLE) ? TIT_SUM_MIDDLE - 1
                                                : difference;
        difference -= part;
    }
    *left = difference;
    return part;
}

/* The first round for a row, without branches. Returns whether something is left. */
static bool take_row(const uint32_t *now, const uint32_t *before, uint32_t width, uint32_t *to) {
    uint32_t most = 0;
    for (uint32_t x = 0; x < width; ++x) {
        const uint32_t even = (now[x] & 0xFF00FFU) + 0x01000100U - (before[x] & 0xFF00FFU) + 0x800080U;
        const uint32_t odd = (now[x] >> 8U & 0xFFU) + 0x100U - (before[x] >> 8U & 0xFFU) + 0x80U;
        /* Each of the three is the difference and 384, which has to be from 256 to 511. */
        most |= ((even & 0x03000300U) ^ 0x01000100U) | ((odd & 0x300U) ^ 0x100U);
        to[x] = (even & 0xFF00FFU) | (odd & 0xFFU) << 8U | 0xFF000000U;
    }
    return most != 0U;
}

bool tit_take_differences(const uint32_t *now, const uint32_t *before, uint32_t width, titellus_rectangle box,
                          uint32_t round, uint32_t *to) {
    bool is_done = true;
    assert(round < MOST_ROUNDS);
    for (uint32_t y = box.top; y < box.top + box.height; ++y) {
        const size_t at = (size_t)y * width + box.left;
        if (round == 0U && !take_row(now + at, before + at, box.width, to + at)) {
            continue;
        }
        for (uint32_t x = 0; x < box.width; ++x) {
            uint32_t pixel = 0xFF000000U;
            for (uint32_t c = 0; c < CHANNELS; ++c) {
                int32_t left = 0;
                const int32_t part = part_of(channel_of(now[at + x], c) - channel_of(before[at + x], c), round, &left);
                pixel |= (uint32_t)(part + TIT_SUM_MIDDLE) << (8U * c);
                is_done = is_done && left == 0;
            }
            to[at + x] = pixel;
        }
    }
    return is_done;
}

/* Appends what all groups of a frame of one value share, or all of it where there is one group. */
static bool put_flat_front(tit_bits *out, int32_t value) {
    tit_tree *tree = tit_new(sizeof *tree);
    tit_code_scratch *scratch = tit_new(sizeof *scratch);
    const uint32_t freq[1] = {1U};
    const tit_uint_config config = {.split = 0};
    tit_prefix_code code[1];
    uint8_t map[TIT_TREE_LEAVES];
    uint32_t leaves = 0;
    bool ok = tree != NULL && scratch != NULL && tit_bits_reserve(out, TIT_BITS_SLACK);
    if (ok) {
        tree->count = 0;
        (void)tit_add_leaf(tree, TIT_PREDICT_ZERO, value, 0U);
        tit_put(out, 3U, 2U); /* default scales, a tree for all */
        ok = tit_put_tree(out, tree, map, &leaves, scratch) && tit_bits_reserve(out, TIT_BITS_SLACK);
    }
    if (ok) {
        tit_build_code(freq, 1U, code, scratch);
        tit_put(out, 0U, 1U); /* no copies */
        tit_put(out, 1U, 1U); /* a prefix code, of a lone symbol that takes no bits */
        ok = tit_put_uint_config(out, config, TIT_MAX_CODE_BITS) && tit_put_alphabet_size(out, 1U) &&
             tit_put_code(out, freq, code, 1U, scratch) && tit_bits_reserve(out, TIT_BITS_SLACK);
    }
    if (ok) {
        tit_put(out, 3U, 4U); /* the shared tree, usual constants, no transforms */
        tit_align(out);
    }
    tit_drop(tree);
    tit_drop(scratch);
    return ok;
}

/* Appends a frame that is flat but for a patch, if there is one. */
static bool put_flat_frame(tit_bits *out, tit_frame *frame, const tit_listed_box *box, int32_t value) {
    static const uint8_t group_header = 3U; /* as above, and no bits for pixels */
    static const tit_listed_place corner = {0U, 0U};
    const uint32_t count = tit_frame_group_count(frame);
    tit_bits front = {0};
    tit_section *groups = malloc(count * sizeof *groups);
    bool ok =
        groups != NULL && (box == NULL || tit_put_listed(&front, box, 1U, &corner)) && put_flat_front(&front, value);
    if (ok) {
        frame->has_patches = box != NULL;
        frame->shared = (tit_section){front.data, front.len};
        for (uint32_t i = 0; i < count; ++i) {
            groups[i] = (count == 1U) ? frame->shared : (tit_section){&group_header, sizeof group_header};
        }
        frame->groups = groups;
        ok = tit_put_frame_header(out, frame) && tit_bits_reserve(out, front.len + count + TIT_BITS_SLACK);
    }
    if (ok) {
        memcpy(out->data + out->len, front.data, front.len);
        out->len += front.len;
        for (uint32_t i = 0; count > 1U && i < count; ++i) {
            out->data[out->len++] = group_header;
        }
    }
    free(groups);
    tit_drop(front.data);
    return ok;
}

bool tit_put_middle_sheet(tit_bits *out, uint32_t width, uint32_t height, uint32_t slot) {
    tit_frame frame = {
        .kind = TIT_FRAME_SHEET, .width = width, .height = height, .group_dim = TIT_MAX_GROUP_DIM, .slot = slot};
    return put_flat_frame(out, &frame, NULL, -TIT_SUM_MIDDLE);
}

bool tit_put_shown_again(tit_bits *out, uint32_t width, uint32_t height, uint32_t from, uint32_t to) {
    const tit_showing showing = {.slot = to};
    const tit_listed_box all = {.slot = from, .width = width, .height = height, .count = 1U, .replaces = true};
    tit_frame frame = {.kind = TIT_FRAME_PICTURE,
                       .width = width,
                       .height = height,
                       .group_dim = TIT_MAX_GROUP_DIM,
                       .showing = &showing};
    return put_flat_frame(out, &frame, &all, 0);
}
