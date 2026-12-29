#include "record_boxes.h"

#include <string.h>

enum {
    CELL = 64, /* pixels of a row that are compared together */
    ROWS = 8, /* that make one row of cells */
    NEAR = 1 << 11, /* pixels without change that cost less than another frame */
};

void tit_copy_frame(const tit_view *view, uint32_t *to) {
    for (uint32_t y = 0; y < view->height; ++y, to += view->width) {
        const uint8_t *from = view->pixels + y * view->stride;
        if (view->bytes == 4U) {
            for (uint32_t x = 0; x < view->width; ++x) {
                uint32_t pixel;
                memcpy(&pixel, from + (size_t)x * sizeof pixel, sizeof pixel);
                to[x] = pixel | 0xFF000000U;
            }
            continue;
        }
        for (uint32_t x = 0; x < view->width; ++x, from += 3) {
            to[x] = (uint32_t)from[0] | (uint32_t)from[1] << 8U | (uint32_t)from[2] << 16U | 0xFF000000U;
        }
    }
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
    uint32_t left = box.width;
    uint32_t right = 0;
    uint32_t top = box.height;
    uint32_t bottom = 0;
    for (uint32_t y = 0; y < box.height; ++y) {
        const size_t at = (size_t)(box.top + y) * width + box.left;
        const uint32_t *n = now + at;
        const uint32_t *b = before + at;
        if (memcmp(n, b, box.width * sizeof *n) == 0) {
            continue;
        }
        top = (y < top) ? y : top;
        bottom = y + 1U;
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

/* Finds the cells of some rows that differ, and adds each run of them. */
static void compare_rows(const uint32_t *now, const uint32_t *before, uint32_t width, uint32_t top, uint32_t rows,
                         tit_boxes *boxes) {
    const size_t at = (size_t)top * width;
    if (memcmp(now + at, before + at, (size_t)rows * width * sizeof *now) == 0) {
        return;
    }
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

void tit_find_boxes(const uint32_t *now, const uint32_t *before, uint32_t width, uint32_t height, tit_boxes *boxes) {
    boxes->count = 0;
    for (uint32_t y = 0; y < height; y += ROWS) {
        compare_rows(now, before, width, y, (height - y < ROWS) ? height - y : ROWS, boxes);
    }
    while (join_nearest(boxes, 0)) {
    }
    for (uint32_t i = 0; i < boxes->count; ++i) {
        boxes->items[i] = tighten(now, before, width, boxes->items[i]);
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
