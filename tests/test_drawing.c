#include "drawing.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "drawing_tree.h"
#include "memory.h"
#include "titellus.h"

/* Pictures of groups with palettes that have much in common, or nothing, are written and read back. */
enum {
    WIDTH = 900,
    HEIGHT = 600,
};

static uint32_t mix(uint32_t v) {
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    v = (v ^ v >> 16U) * 0x45D9F3BU;
    return v ^ v >> 16U;
}

/* Where the colours of a picture are. */
typedef enum layout {
    SPREAD, /* in all groups */
    APART, /* so many in each group, which no other group has */
    AGAIN, /* the same, with the same few rows over and over within a group */
} layout;

/* Blocks in one of so many colours. They are wide where copies are wanted, which are not looked for in noise. */
static void fill(uint32_t *pixels, uint32_t colours, layout kind, bool has_alpha) {
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint32_t group = y / TIT_DRAWING_GROUP * 4U + x / TIT_DRAWING_GROUP;
            const uint32_t row = (kind == AGAIN) ? y % 8U : y;
            const uint32_t first = (kind == SPREAD) ? 1U : 1U + group * colours;
            const uint32_t colour = mix(first + mix(x / ((kind == SPREAD) ? 2U : 8U) + row * WIDTH) % colours);
            pixels[(size_t)y * WIDTH + x] = has_alpha ? colour : colour | 0xFF000000U;
        }
    }
}

/* Returns the size of the file, or 0 where there is none. */
static size_t check_colours(uint32_t colours, layout kind, bool has_alpha, bool must_fit, bool is_wide) {
    uint32_t *pixels = malloc((size_t)WIDTH * HEIGHT * sizeof *pixels);
    uint32_t *back = malloc((size_t)WIDTH * HEIGHT * sizeof *back);
    CHECK(pixels != NULL && back != NULL);
    fill(pixels, colours, kind, has_alpha);
    tit_pool *pool = tit_pool_open(3U, 3U, NULL);
    CHECK(pool != NULL);
    const tit_view view = {
        .pixels = (const uint8_t *)pixels,
        .stride = WIDTH * sizeof *pixels,
        .width = WIDTH,
        .height = HEIGHT,
        .bytes = 4U,
        .ignored = has_alpha ? 0U : 0xFF000000U,
    };
    const tit_drawing drawing = {
        .frame = {.kind = TIT_FRAME_PICTURE,
                  .width = WIDTH,
                  .height = HEIGHT,
                  .group_dim = TIT_DRAWING_GROUP,
                  .has_alpha = has_alpha},
        .view = &view,
    };
    tit_file frames = {0};
    bool fits = false;
    size_t size = 0;
    CHECK(tit_add_drawing(&frames, pool, &drawing, &fits) && fits == must_fit);
    if (fits) {
        CHECK(frames.is_wide == is_wide);
        tit_bits header = {0};
        tit_file file = {0};
        const tit_format format = tit_usual_format(has_alpha);
        CHECK(tit_put_file_header(&header, pool, WIDTH, HEIGHT, &format, &frames) && tit_add_bits(&file, &header) &&
              tit_add_parts(&file, frames.parts, frames.count));
        uint8_t *joined = tit_join_file(pool, &file, &size);
        CHECK(joined != NULL);
        CHECK(titellus_read(joined, size, NULL, TITELLUS_RGBA, (uint8_t *)back, WIDTH * sizeof *back) == TITELLUS_OK);
        CHECK(memcmp(pixels, back, (size_t)WIDTH * HEIGHT * sizeof *back) == 0);
        titellus_free(joined);
    }
    tit_pool_close(pool);
    free(pixels);
    free(back);
    return size;
}

static uint32_t count_leaves(const tit_tree *tree, uint32_t node) {
    const tit_node *n = &tree->nodes[node];
    return (n->property == TIT_LEAF)
               ? 1U
               : count_leaves(tree, n->data.question.above) + count_leaves(tree, n->data.question.below);
}

/* Readers refuse trees of more leaves than a small picture may have, so a tree can be kept below any number. */
static void check_tree_limit(void) {
    enum { MANY = 1000, FEW = 100 };
    uint32_t leaves[2];
    for (uint32_t i = 0; i < 2U; ++i) {
        const uint32_t most = (i == 0U) ? MANY : FEW;
        tit_box_sums *sums = calloc(1U, sizeof *sums);
        tit_tree *tree = calloc(1U, sizeof *tree);
        tit_drawing_leaves *made = calloc(1U, sizeof *made);
        tit_pool *pool = tit_pool_open(3U, 3U, NULL);
        CHECK(sums != NULL && tree != NULL && made != NULL && pool != NULL);
        for (uint32_t box = 0; box < TIT_BOXES; ++box) {
            for (uint32_t guess = 0; guess < TIT_GUESSES; ++guess) { /* mostly one number, another one in each box */
                sums->boxes[box].of[guess][mix(box + 1U) % 16U] = 5000U;
            }
        }
        uint16_t root;
        CHECK(tit_grow_drawing_tree(tree, made, &root, pool, sums, 1U, 0U, most));
        leaves[i] = count_leaves(tree, root);
        CHECK(leaves[i] <= most && made->count <= leaves[i]);
        tit_pool_close(pool);
        free(made);
        free(tree);
        free(sums);
    }
    CHECK(leaves[0] > FEW);
}

int main(int count, char **arguments) {
    const uint32_t step = step_of(count, arguments);
    check_tree_limit();
    for (uint32_t i = 0; i < 2U; i += step) {
        const bool has_alpha = i != 0U;
        (void)check_colours(1U, SPREAD, has_alpha, true, false);
        (void)check_colours(300U, SPREAD, has_alpha, true, false);
        (void)check_colours(9000U, SPREAD, has_alpha, true, false);
        (void)check_colours(30000U, SPREAD, has_alpha, true, false);
        (void)check_colours(45000U, SPREAD, has_alpha, true, true);
        CHECK(check_colours(1U << 30U, SPREAD, has_alpha, false, false) == 0U);
        /* The palettes are wider than the groups at the right edge. */
        const size_t once = check_colours(300U, APART, has_alpha, true, false);
        const size_t again = check_colours(300U, AGAIN, has_alpha, true, false);
        CHECK(again < once / 4U); /* which takes copies */
        if (step == 1U) {
            (void)check_colours(9000U, APART, has_alpha, true, false);
        }
        (void)check_colours(1U, APART, has_alpha, true, false);
    }
    return 0;
}
