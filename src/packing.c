#include "packing.h"

#include <string.h>

#include "memory.h"

/* Columns below which the sheet is free from the same row on. They lie side by side over the whole width. */
typedef struct step {
    uint32_t x;
    uint32_t y;
    uint32_t width;
} step;

/* The row from which on a box fits that starts at the left of this step, or none when it is too wide there. */
static uint32_t row_above(const step *steps, uint32_t count, uint32_t at, uint32_t width) {
    uint32_t y = 0;
    for (uint32_t i = at; i < count; ++i) {
        y = (steps[i].y > y) ? steps[i].y : y;
        if (steps[i].width >= width) {
            return y;
        }
        width -= steps[i].width;
    }
    return UINT32_MAX;
}

/* Lays a box on the steps from this one on. There has to be room for one more. */
static uint32_t cover(step *steps, uint32_t count, uint32_t at, const tit_box *box) {
    uint32_t end = at;
    uint32_t left = box->width;
    while (end < count && steps[end].width <= left) {
        left -= steps[end].width;
        end += 1U;
    }
    if (left > 0U) {
        steps[end].x += left;
        steps[end].width -= left;
    }
    memmove(steps + at + 1U, steps + end, (count - end) * sizeof *steps);
    steps[at] = (step){.x = box->x, .y = box->y + box->height, .width = box->width};
    return count - (end - at) + 1U;
}

/* Whether a line of the grid begins at this column. */
static bool is_line(uint32_t x, uint32_t grid) {
    return grid != 0U && (x & (grid - 1U)) == 0U;
}

/* Joins a step with those beside it that are as high, but not over a line. */
static uint32_t join(step *steps, uint32_t count, uint32_t at, uint32_t grid) {
    at -= (at > 0U && steps[at - 1U].y == steps[at].y && !is_line(steps[at].x, grid)) ? 1U : 0U;
    while (at + 1U < count && steps[at + 1U].y == steps[at].y && !is_line(steps[at + 1U].x, grid)) {
        steps[at].width += steps[at + 1U].width;
        memmove(steps + at + 1U, steps + at + 2U, (count - at - 2U) * sizeof *steps);
        count -= 1U;
    }
    return count;
}

/* Parts a step at the lines that it lies across, so that a box can begin there. Returns the last part. */
static uint32_t part(step *steps, uint32_t *count, uint32_t at, uint32_t grid) {
    while (grid != 0U && (steps[at].x & (grid - 1U)) + steps[at].width > grid) {
        const uint32_t width = grid - (steps[at].x & (grid - 1U));
        memmove(steps + at + 1U, steps + at, (*count - at) * sizeof *steps);
        *count += 1U;
        steps[at].width = width;
        at += 1U;
        steps[at].x += width;
        steps[at].width -= width;
    }
    return at;
}

bool tit_pack_boxes(tit_box *boxes, uint32_t count, const tit_packing *sheet) {
    const uint32_t grid = sheet->grid;
    const size_t lines = (grid != 0U) ? sheet->limit / grid : 0U;
    /* A box adds a step at most, and parts are never joined, so that there is one more for each line at most. */
    step *steps = tit_new(((size_t)count + lines + 3U) * sizeof *steps);
    if (steps == NULL) {
        return false;
    }
    uint32_t step_count = 1;
    steps[0] = (step){.y = sheet->top, .width = sheet->limit};
    (void)part(steps, &step_count, 0U, grid);
    for (uint32_t i = 0; i < count; ++i) {
        tit_box *b = &boxes[i];
        uint32_t best = 0;
        uint32_t least = UINT32_MAX;
        for (uint32_t at = 0; at < step_count && sheet->limit - steps[at].x >= b->width; ++at) {
            if (tit_clear_of_lines(steps[at].x, b->width, grid) != steps[at].x) {
                continue;
            }
            const uint32_t y = row_above(steps, step_count, at, b->width);
            const uint32_t clear = (y < least) ? tit_clear_of_lines(y, b->height, grid) : y;
            best = (clear < least) ? at : best;
            least = (clear < least) ? clear : least;
        }
        b->x = steps[best].x;
        b->y = least;
        step_count = cover(steps, step_count, best, b);
        const uint32_t last = part(steps, &step_count, best, grid);
        step_count = join(steps, step_count, last, grid);
        step_count = (last != best) ? join(steps, step_count, best, grid) : step_count;
    }
    tit_drop(steps);
    return true;
}
