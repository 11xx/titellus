#include "copies.h"

#include <string.h>

#include "memory.h"

enum {
    PROBE = 4, /* numbers that a candidate has to share */
    TRIES = 1,
    BASE_COST = 10 * TIT_COST_BIT, /* of a copy, besides the bits of its distance and its length */
    LEAST_COST = 10 * TIT_COST_BIT, /* what the first numbers have to cost to be worth a search */
    NEAR = 120, /* codes for small steps */
    NEAR_ROWS = 8,
    NEAR_COLUMNS = 8,
    ENTIRE = 256, /* copies as long as this are taken without a look at the next number */
};

static uint32_t floor_log2(uint32_t v) {
    return 31U - (uint32_t)__builtin_clz(v);
}

static uint32_t hash_of(const uint32_t *v) {
    const uint32_t h = (v[0] * 0x9E3779B1U) ^ (v[1] * 0x85EBCA77U) ^ (v[2] * 0xC2B2AE3DU) ^ (v[3] * 0x27D4EB2FU);
    return (h ^ h >> 15U) * 0x2545F491U >> (32U - TIT_COPY_HASH_BITS);
}

/* What the best copy that starts here saves. */
static int32_t best_copy(const tit_copy_finder *f, const uint32_t *numbers, const uint32_t *spent, uint32_t at,
                         uint32_t count, tit_copy *best) {
    int32_t most = 0;
    uint32_t candidate = f->heads[hash_of(numbers + at)];
    for (uint32_t tries = TRIES; candidate != 0U && tries > 0U; --tries, candidate = f->chain[candidate - 1U]) {
        const uint32_t from = candidate - 1U;
        uint32_t length = 0;
        while (at + length < count && numbers[from + length] == numbers[at + length]) {
            length += 1U;
        }
        if (length < PROBE) {
            continue;
        }
        const uint32_t distance = at - from;
        const uint32_t cost =
            BASE_COST + (floor_log2(distance) * 3U / 4U + floor_log2(length) / 2U) * (uint32_t)TIT_COST_BIT;
        const int32_t saved = (int32_t)(spent[at + length] - spent[at]) - (int32_t)cost;
        if (saved > most) {
            most = saved;
            *best = (tit_copy){.at = at, .length = length, .distance = distance};
        }
    }
    return most;
}

static void remember(tit_copy_finder *f, const uint32_t *numbers, uint32_t at) {
    uint32_t *head = &f->heads[hash_of(numbers + at)];
    f->chain[at] = *head;
    *head = at + 1U;
}

bool tit_find_copies(tit_copy_finder *f, const uint32_t *numbers, const uint32_t *spent, uint32_t count) {
    memset(f->heads, 0, sizeof f->heads);
    f->count = 0;
    uint32_t *chain = tit_grow(f->chain, &f->chain_capacity, count, sizeof *chain);
    if (chain == NULL) {
        return false;
    }
    f->chain = chain;
    uint32_t at = 0;
    while (at + PROBE < count) {
        if (spent[at + PROBE] - spent[at] < LEAST_COST) {
            at += 1U;
            continue;
        }
        tit_copy copy = {0};
        int32_t saved = best_copy(f, numbers, spent, at, count, &copy);
        remember(f, numbers, at);
        if (saved <= 0) {
            at += 1U;
            continue;
        }
        while (copy.length < ENTIRE && copy.at + 1U + PROBE < count) {
            tit_copy later = {0};
            const int32_t more = best_copy(f, numbers, spent, copy.at + 1U, count, &later);
            if (more <= saved) {
                break;
            }
            remember(f, numbers, copy.at + 1U);
            saved = more;
            copy = later;
        }
        tit_copy *copies = tit_grow(f->copies, &f->capacity, f->count + 1U, sizeof *copies);
        if (copies == NULL) {
            return false;
        }
        f->copies = copies;
        copies[f->count++] = copy;
        for (uint32_t i = copy.at + 1U; i < copy.at + copy.length && i + PROBE < count; ++i) {
            if (spent[i + PROBE] - spent[i] >= LEAST_COST) {
                remember(f, numbers, i);
            }
        }
        at = copy.at + copy.length;
    }
    return true;
}

/*
 * The codes of small steps, by rows up and then by columns left, from 8 to the right to 8 to the left. 255 stands for a
 * step without one.
 */
static const uint8_t near_codes[NEAR_ROWS][2 * NEAR_COLUMNS + 1] = {
    {255, 255, 255, 255, 255, 255, 255, 255, 255, 1, 5, 13, 23, 39, 55, 73, 96},
    {255, 79, 59, 43, 27, 17, 9, 3, 0, 2, 8, 16, 26, 42, 58, 78, 101},
    {255, 87, 63, 47, 33, 21, 11, 7, 4, 6, 10, 20, 32, 46, 62, 86, 102},
    {255, 91, 71, 53, 38, 29, 19, 15, 12, 14, 18, 28, 37, 52, 70, 90, 105},
    {255, 100, 83, 67, 49, 36, 31, 25, 22, 24, 30, 35, 48, 66, 82, 99, 110},
    {255, 109, 95, 77, 65, 51, 45, 41, 34, 40, 44, 50, 64, 76, 94, 108, 115},
    {255, 114, 104, 93, 81, 69, 61, 57, 54, 56, 60, 68, 80, 92, 103, 113, 118},
    {255, 117, 112, 107, 98, 89, 85, 75, 72, 74, 84, 88, 97, 106, 111, 116, 119},
};

uint32_t tit_distance_code(uint32_t distance, uint32_t width) {
    const uint32_t row = (distance + NEAR_COLUMNS) / width;
    const uint32_t column = distance + NEAR_COLUMNS - row * width;
    if (row < NEAR_ROWS && column <= 2U * NEAR_COLUMNS && near_codes[row][column] < NEAR) {
        return near_codes[row][column];
    }
    return distance + NEAR - 1U;
}
