#include "copies.h"

#include <string.h>

#include "memory.h"

enum {
    HASH_BITS = 13,
    PROBE = 4, /* numbers that a candidate has to share */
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
    return (h ^ h >> 15U) * 0x2545F491U >> (32U - HASH_BITS);
}

/* What a copy saves that starts here, from the last place where the same numbers stood. */
static int32_t find_copy(uint32_t candidate, const uint32_t *numbers, const uint32_t *spent, uint32_t at,
                         uint32_t count, tit_copy *copy) {
    const uint32_t from = candidate - (uint32_t)(candidate != 0U);
    uint64_t here[2];
    uint64_t there[2];
    memcpy(here, numbers + at, sizeof here);
    memcpy(there, numbers + from, sizeof there);
    if (((here[0] ^ there[0]) | (here[1] ^ there[1]) | (uint64_t)(candidate == 0U)) != 0U) {
        return 0;
    }
    uint32_t length = PROBE;
    while (at + length < count && numbers[from + length] == numbers[at + length]) {
        length += 1U;
    }
    const uint32_t distance = at - from;
    const uint32_t cost =
        BASE_COST + (floor_log2(distance) * 3U / 4U + floor_log2(length) / 2U) * (uint32_t)TIT_COST_BIT;
    *copy = (tit_copy){.at = at, .length = length, .distance = distance};
    return (int32_t)(spent[at + length] - spent[at]) - (int32_t)cost;
}

static void remember(uint32_t *heads, const uint32_t *numbers, uint32_t at) {
    heads[hash_of(numbers + at)] = at + 1U;
}

bool tit_find_copies(tit_copies *copies, const uint32_t *numbers, const uint32_t *spent, uint32_t count) {
    /* One more than the last place of each hash, or 0. */
    uint32_t *heads = tit_new_zeroed((size_t)1U << HASH_BITS, sizeof *heads);
    if (heads == NULL) {
        return false;
    }
    bool ok = true;
    uint32_t at = 0;
    while (at + PROBE < count) {
        if (spent[at + PROBE] - spent[at] < LEAST_COST) {
            at += 1U;
            continue;
        }
        tit_copy copy = {0};
        uint32_t *head = &heads[hash_of(numbers + at)];
        int32_t saved = find_copy(*head, numbers, spent, at, count, &copy);
        *head = at + 1U;
        if (saved <= 0) {
            at += 1U;
            continue;
        }
        while (copy.length < ENTIRE && copy.at + 1U + PROBE < count) {
            tit_copy later = {0};
            head = &heads[hash_of(numbers + copy.at + 1U)];
            const int32_t more = find_copy(*head, numbers, spent, copy.at + 1U, count, &later);
            if (more <= saved) {
                break;
            }
            *head = copy.at + 2U;
            saved = more;
            copy = later;
        }
        tit_copy *grown = tit_grow(copies->items, &copies->capacity, copies->count + 1U, sizeof *grown);
        if (grown == NULL) {
            ok = false;
            break;
        }
        copies->items = grown;
        grown[copies->count++] = copy;
        for (uint32_t i = copy.at + 1U; i < copy.at + copy.length && i + PROBE < count; ++i) {
            if (spent[i + PROBE] - spent[i] >= LEAST_COST) {
                remember(heads, numbers, i);
            }
        }
        at = copy.at + copy.length;
    }
    tit_drop(heads);
    return ok;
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
