#include "jpeg_data.h"

#include <string.h>

const uint8_t tij_zigzag[TIJ_COEFFICIENTS] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

bool tij_grow(tit_guard *guard, void **items, uint32_t *room, uint32_t count, size_t size) {
    if (count < *room) {
        return true;
    }
    const uint32_t larger = *room + *room / 2U + 16U;
    void *grown = tit_guard_grow(guard, *items, larger, size);
    if (grown == NULL) {
        return false;
    }
    *items = grown;
    *room = larger;
    return true;
}

void tij_jpeg_close(tit_guard *guard, tij_jpeg *jpeg) {
    for (uint32_t i = 0; i < jpeg->scan_count; ++i) {
        tit_guard_free(guard, jpeg->scans[i].breaks);
        tit_guard_free(guard, jpeg->scans[i].idle);
    }
    for (uint32_t i = 0; i < TIJ_COMPONENTS; ++i) {
        tit_guard_free(guard, jpeg->components[i].blocks);
    }
    tit_guard_free(guard, jpeg->scans);
    tit_guard_free(guard, jpeg->huffman);
    tit_guard_free(guard, jpeg->markers);
    tit_guard_free(guard, jpeg->apps.items);
    tit_guard_free(guard, jpeg->comments.items);
    tit_guard_free(guard, jpeg->between.items);
    tit_guard_free(guard, jpeg->padding);
    *jpeg = (tij_jpeg){0};
}

uint32_t tij_most_across(const tij_jpeg *jpeg) {
    uint32_t most = 1;
    for (uint32_t i = 0; i < jpeg->component_count; ++i) {
        most = (jpeg->components[i].across > most) ? jpeg->components[i].across : most;
    }
    return most;
}

uint32_t tij_most_down(const tij_jpeg *jpeg) {
    uint32_t most = 1;
    for (uint32_t i = 0; i < jpeg->component_count; ++i) {
        most = (jpeg->components[i].down > most) ? jpeg->components[i].down : most;
    }
    return most;
}

titellus_status tij_jpeg_open_blocks(tit_guard *guard, tij_jpeg *jpeg) {
    const uint32_t columns = tij_divide_up(jpeg->width, 8U * tij_most_across(jpeg));
    const uint32_t rows = tij_divide_up(jpeg->height, 8U * tij_most_down(jpeg));
    for (uint32_t i = 0; i < jpeg->component_count; ++i) {
        tij_component *c = &jpeg->components[i];
        c->columns = columns * c->across;
        c->rows = rows * c->down;
        c->blocks = tit_guard_calloc(guard, (size_t)c->columns * c->rows, TIJ_COEFFICIENTS * sizeof *c->blocks);
        if (c->blocks == NULL) {
            return tit_guard_status(guard);
        }
    }
    return TITELLUS_OK;
}

tij_scan_shape tij_scan_shape_of(const tij_jpeg *jpeg, const tij_scan *scan) {
    const uint32_t across = tij_most_across(jpeg);
    const uint32_t down = tij_most_down(jpeg);
    if (scan->count > 1U) {
        return (tij_scan_shape){tij_divide_up(jpeg->width, 8U * across), tij_divide_up(jpeg->height, 8U * down)};
    }
    const tij_component *c = &jpeg->components[scan->parts[0].component];
    return (tij_scan_shape){
        .columns = tij_divide_up(jpeg->width * c->across, 8U * across),
        .rows = tij_divide_up(jpeg->height * c->down, 8U * down),
    };
}

uint64_t tij_scan_blocks(const tij_jpeg *jpeg, const tij_scan *scan) {
    const tij_scan_shape shape = tij_scan_shape_of(jpeg, scan);
    uint32_t each = 0;
    for (uint32_t i = 0; i < scan->count; ++i) {
        const tij_component *c = &jpeg->components[scan->parts[i].component];
        each += (scan->count > 1U) ? (uint32_t)c->across * c->down : 1U;
    }
    return (uint64_t)shape.columns * shape.rows * each;
}

uint64_t tij_most_scan_blocks(const tij_jpeg *jpeg) {
    enum { LEAST = 1 << 24, SCANS = 64 };
    uint64_t blocks = 0;
    for (uint32_t i = 0; i < jpeg->component_count; ++i) {
        blocks += (uint64_t)jpeg->components[i].columns * jpeg->components[i].rows;
    }
    return LEAST + blocks * SCANS;
}

bool tij_jpeg_is_rgb(const tij_jpeg *jpeg) {
    enum { ADOBE_SIZE = 15, ADOBE_COLOURS = 14 };
    if (jpeg->component_count != 3U || memchr(jpeg->markers, TIJ_APP, jpeg->marker_count) != NULL) {
        return false;
    }
    for (uint32_t i = 0; i < jpeg->apps.count; ++i) {
        const tij_bytes b = jpeg->apps.items[i].bytes;
        if (b.size == ADOBE_SIZE && b.data[0] == TIJ_APP + 14 && memcmp(b.data + 3, "Adobe", 5) == 0) {
            return b.data[ADOBE_COLOURS] == 0U;
        }
    }
    return jpeg->components[0].id == 'R' && jpeg->components[1].id == 'G' && jpeg->components[2].id == 'B';
}
