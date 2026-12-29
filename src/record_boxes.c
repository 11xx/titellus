#include "record_boxes.h"

#include <string.h>

enum {
    CELL = 64, /* pixels of a row that are compared together */
    NEAR = 1 << 11, /* pixels without change that cost less than another frame */
};

/* Copies a row of pixels with a fourth byte of 255. */
static void copy_row(const uint8_t *from, uint32_t bytes, uint32_t width, uint32_t *to) {
    if (bytes == 4U) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t pixel;
            memcpy(&pixel, from + (size_t)x * sizeof pixel, sizeof pixel);
            to[x] = pixel | 0xFF000000U;
        }
        return;
    }
    for (uint32_t x = 0; x < width; ++x, from += 3) {
        to[x] = (uint32_t)from[0] | (uint32_t)from[1] << 8U | (uint32_t)from[2] << 16U | 0xFF000000U;
    }
}

/* Whether a row of pixels of four bytes is that of a copy, whatever the fourth byte is. */
static bool is_row_same(const uint8_t *from, const uint32_t *copy, uint32_t width) {
    uint32_t odd = 0;
    for (uint32_t x = 0; x < width; ++x) {
        uint32_t pixel;
        memcpy(&pixel, from + (size_t)x * sizeof pixel, sizeof pixel);
        odd |= pixel ^ copy[x];
    }
    return (odd & 0xFFFFFFU) == 0U;
}

static uint64_t area_of(titellus_rectangle r) {
    return (uint64_t)r.width * r.height;
}

static titellus_rectangle join(titellus_rectangle a, titellus_rectangle b) {
    const uint32_t left = (a.left < b.left) ? a.left : b.left;
    const uint32_t top = (a.top < b.top) ? a.top : b.top;
    const uint32_t right = (a.left + a.width > b.left + b.width) ? a.left + a.width : b.left + b.width;
    const uint32_t bottom = (a.top + a.height > b.top + b.height) ? a.top + a.height : b.top + b.height;
    return (titellus_rectangle){.left = left, .top = top, .width = right - left, .height = bottom - top};
}

/* Pixels that belong to the two boxes only once they are one. */
static int64_t cost_of_join(titellus_rectangle a, titellus_rectangle b) {
    return (int64_t)area_of(join(a, b)) - (int64_t)area_of(a) - (int64_t)area_of(b);
}

/* Joins those two that lie nearest, unless they are farther apart than this. */
static bool join_nearest(tit_boxes *b, int64_t most) {
    uint32_t first = 0;
    uint32_t second = 0;
    int64_t least = INT64_MAX;
    for (uint32_t i = 0; i < b->count; ++i) {
        for (uint32_t k = i + 1U; k < b->count; ++k) {
            const int64_t cost = cost_of_join(b->items[i], b->items[k]);
            if (cost < least) {
                least = cost;
                first = i;
                second = k;
            }
        }
    }
    if (second == 0U || least > most) {
        return false;
    }
    b->items[first] = join(b->items[first], b->items[second]);
    b->items[second] = b->items[--b->count];
    return true;
}

static void add_box(tit_boxes *b, titellus_rectangle box) {
    for (uint32_t i = 0; i < b->count; ++i) {
        const titellus_rectangle *o = &b->items[i];
        if (box.left <= o->left + o->width && o->left <= box.left + box.width && box.top <= o->top + o->height) {
            b->items[i] = join(*o, box);
            return;
        }
    }
    if (b->count == TIT_BOX_ROOM) {
        join_nearest(b, INT64_MAX);
    }
    b->items[b->count++] = box;
}

/* Cuts off what is alike at the sides of a box. */
static titellus_rectangle tighten(const uint32_t *now, const uint32_t *before, uint32_t width, titellus_rectangle box) {
    const size_t corner = (size_t)box.top * width + box.left;
    uint32_t top = 0;
    uint32_t bottom = box.height;
    while (top < bottom && memcmp(now + corner + (size_t)top * width, before + corner + (size_t)top * width,
                                  box.width * sizeof *now) == 0) {
        top += 1U;
    }
    while (bottom > top && memcmp(now + corner + (size_t)(bottom - 1U) * width,
                                  before + corner + (size_t)(bottom - 1U) * width, box.width * sizeof *now) == 0) {
        bottom -= 1U;
    }
    uint32_t left = box.width;
    uint32_t right = 0;
    for (uint32_t y = top; y < bottom; ++y) {
        const uint32_t *n = now + corner + (size_t)y * width;
        const uint32_t *b = before + corner + (size_t)y * width;
        uint32_t x = 0;
        while (x < left && n[x] == b[x]) {
            x += 1U;
        }
        left = x;
        x = box.width;
        while (x > right && n[x - 1U] == b[x - 1U]) {
            x -= 1U;
        }
        right = x;
    }
    return (titellus_rectangle){
        .left = box.left + left, .top = box.top + top, .width = right - left, .height = bottom - top};
}

/* Finds the cells of a block that differ, of which there is one, and adds each run of them. */
static void compare_cells(const uint32_t *now, const uint32_t *before, uint32_t width, uint32_t top, uint32_t rows,
                          tit_boxes *boxes) {
    const size_t at = (size_t)top * width;
    uint32_t start = width;
    for (uint32_t x = 0; x < width + CELL; x += CELL) {
        bool differs = false;
        const uint32_t cell = (x >= width) ? 0U : (width - x < CELL) ? width - x : CELL;
        for (uint32_t y = 0; y < rows && cell > 0U && !differs; ++y) {
            const size_t row = at + (size_t)y * width + x;
            differs = memcmp(now + row, before + row, cell * sizeof *now) != 0;
        }
        if (differs) {
            start = (start == width) ? x : start;
        } else if (start < width) {
            const uint32_t end = (x < width) ? x : width;
            add_box(boxes, (titellus_rectangle){.left = start, .top = top, .width = end - start, .height = rows});
            start = width;
        }
    }
}

/* Whether a block is that of a copy. Pixels of three bytes are copied first, those of four only when they are new. */
static bool take_block(const tit_view *view, const uint32_t *before, uint32_t *now, uint32_t top, uint32_t rows) {
    const uint8_t *from = view->pixels + (size_t)top * view->stride;
    const size_t at = (size_t)top * view->width;
    bool is_same = before != NULL;
    if (view->bytes == 4U) {
        for (uint32_t y = 0; is_same && y < rows; ++y) {
            is_same = is_row_same(from + y * view->stride, before + at + (size_t)y * view->width, view->width);
        }
        if (is_same) {
            return true;
        }
    }
    for (uint32_t y = 0; y < rows; ++y) {
        copy_row(from + y * view->stride, view->bytes, view->width, now + at + (size_t)y * view->width);
    }
    return is_same && memcmp(now + at, before + at, (size_t)rows * view->width * sizeof *now) == 0;
}

void tit_take_frame(const tit_view *view, const tit_screen *before, tit_screen *now, uint64_t *last_stamp,
                    tit_boxes *boxes) {
    const uint32_t blocks = tit_block_count(view->height);
    const uint32_t *old = (before != NULL) ? before->pixels : NULL;
    const uint64_t former_stamp = *last_stamp;
    boxes->count = 0;
    for (uint32_t b = 0; b < blocks; ++b) {
        const uint32_t top = b * TIT_BLOCK_ROWS;
        const uint32_t rows = (view->height - top < TIT_BLOCK_ROWS) ? view->height - top : TIT_BLOCK_ROWS;
        if (take_block(view, old, now->pixels, top, rows)) {
            now->stamps[b] = (view->bytes == 4U) ? now->stamps[b] : before->stamps[b];
            continue;
        }
        now->stamps[b] = ++*last_stamp;
        if (before != NULL) {
            compare_cells(now->pixels, old, view->width, top, rows, boxes);
        }
    }
    if (before == NULL) {
        *boxes = (tit_boxes){.items = {{.width = view->width, .height = view->height}}, .count = 1U};
        return;
    }
    if (boxes->count == 0U) {
        return;
    }
    for (uint32_t b = 0; b < blocks; ++b) { /* what has not changed since the frame before, but since this copy */
        const uint32_t top = b * TIT_BLOCK_ROWS;
        const uint32_t rows = (view->height - top < TIT_BLOCK_ROWS) ? view->height - top : TIT_BLOCK_ROWS;
        if (now->stamps[b] <= former_stamp && now->stamps[b] != before->stamps[b]) {
            const size_t at = (size_t)top * view->width;
            memcpy(now->pixels + at, old + at, (size_t)rows * view->width * sizeof *old);
            now->stamps[b] = before->stamps[b];
        }
    }
    while (join_nearest(boxes, 0)) {
    }
    for (uint32_t i = 0; i < boxes->count; ++i) {
        boxes->items[i] = tighten(now->pixels, old, view->width, boxes->items[i]);
    }
    while (join_nearest(boxes, (boxes->count > TIT_MOST_BOXES) ? INT64_MAX : NEAR)) {
    }
}

uint64_t tit_boxes_area(const tit_boxes *boxes) {
    uint64_t area = 0;
    for (uint32_t i = 0; i < boxes->count; ++i) {
        area += area_of(boxes->items[i]);
    }
    return area;
}
