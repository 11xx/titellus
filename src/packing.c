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

/* Joins a step with those beside it that are as high. */
static uint32_t join(step *steps, uint32_t count, uint32_t at) {
    at -= (at > 0U && steps[at - 1U].y == steps[at].y) ? 1U : 0U;
    while (at + 1U < count && steps[at + 1U].y == steps[at].y) {
        steps[at].width += steps[at + 1U].width;
        memmove(steps + at + 1U, steps + at + 2U, (count - at - 2U) * sizeof *steps);
        count -= 1U;
    }
    return count;
}

bool tit_pack_boxes(tit_box *boxes, uint32_t count, uint32_t limit) {
    step *steps = tit_new(((size_t)count + 2U) * sizeof *steps);
    if (steps == NULL) {
        return false;
    }
    uint32_t step_count = 1;
    steps[0] = (step){.width = limit};
    for (uint32_t i = 0; i < count; ++i) {
        tit_box *b = &boxes[i];
        uint32_t best = 0;
        uint32_t least = UINT32_MAX;
        for (uint32_t at = 0; at < step_count && limit - steps[at].x >= b->width; ++at) {
            const uint32_t y = row_above(steps, step_count, at, b->width);
            best = (y < least) ? at : best;
            least = (y < least) ? y : least;
        }
        b->x = steps[best].x;
        b->y = least;
        step_count = cover(steps, step_count, best, b);
        step_count = join(steps, step_count, best);
    }
    tit_drop(steps);
    return true;
}
