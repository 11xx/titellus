#include "words.h"

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "columns.h"
#include "copies.h"
#include "ground.h"
#include "memory.h"
#include "scan.h"

/* Marks on a page are told apart as they are by definition, whatever way is taken to read them in a hurry. */
enum {
    PAGES = 1500,
    MOST_WIDTH = 210,
    MOST_HEIGHT = 90,
    GROUNDS = 3,
};

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13U;
    *state ^= *state >> 17U;
    *state ^= *state << 5U;
    return *state >> 8U;
}

/* Boxes of ground with marks on them, some at the edges. The memory ends with the last pixel. */
static uint8_t *draw_marks(tit_view *v, uint32_t *random) {
    static const uint32_t grounds[GROUNDS] = {0xFFFFFFU, 0xF0F0F0U, 0x102030U};
    const uint32_t used = v->width * v->bytes;
    v->stride = used + next_random(random) % 5U;
    uint8_t *pixels = calloc(1, (v->height - 1U) * v->stride + used);
    CHECK(pixels != NULL);
    const uint32_t border = (next_random(random) % 2U == 0U) ? v->width : next_random(random) % v->width;
    const uint32_t kinds = 1U + next_random(random) % 4U;
    for (uint32_t y = 0; y < v->height; ++y) {
        for (uint32_t x = 0; x < v->width; ++x) {
            const uint32_t ground = grounds[(x >= border) ? 1U : 0U];
            memcpy(pixels + y * v->stride + (size_t)x * v->bytes, &ground, 3U);
        }
    }
    const uint32_t marks = v->width * v->height / 200U + 1U;
    for (uint32_t i = 0; i < marks; ++i) {
        const uint32_t x0 = next_random(random) % v->width;
        const uint32_t y0 = next_random(random) % v->height;
        const uint32_t width = 1U + next_random(random) % ((kinds == 1U) ? 40U : 9U);
        const uint32_t height = 1U + next_random(random) % 12U;
        for (uint32_t y = y0; y < y0 + height && y < v->height; ++y) {
            for (uint32_t x = x0; x < x0 + width && x < v->width; ++x) {
                const uint32_t ink = next_random(random) % 5U * 0x10204U;
                if (next_random(random) % 3U != 0U) {
                    memcpy(pixels + y * v->stride + (size_t)x * v->bytes, &ink, 3U);
                }
            }
        }
    }
    return pixels;
}

static void find_maps(tit_maps *maps, const tit_view *v) {
    *maps = (tit_maps){.words = tit_row_words(v->width), .height = v->height};
    const size_t size = maps->words * v->height * sizeof(uint64_t);
    maps->like_left = malloc(size);
    maps->like_up = malloc(size);
    maps->ground = malloc(size);
    uint64_t *scratch = malloc(tit_ground_scratch(maps, v->height) * sizeof *scratch);
    CHECK(maps->like_left != NULL && maps->like_up != NULL && maps->ground != NULL && scratch != NULL);
    for (uint32_t y = 0; y < v->height; ++y) {
        tit_scan_row(v, y, NULL, maps->like_left + y * maps->words, maps->like_up + y * maps->words);
    }
    tit_find_ground(maps, 0U, v->height, scratch);
    free(scratch);
}

static bool is_ground(const tit_maps *maps, uint32_t x, uint32_t y) {
    return (maps->ground[y * maps->words + x / 64U] >> (x % 64U) & 1U) != 0U;
}

/* What stays the same from row to row through a block of rows is ground, and so are even runs that fill half a word. */
static void check_ground(const tit_maps *maps) {
    for (uint32_t top = 0; top + TIT_GROUND_BLOCK <= maps->height; top += TIT_GROUND_BLOCK) {
        for (size_t i = 0; i < maps->words; ++i) {
            uint64_t still = ~UINT64_C(0);
            for (uint32_t y = top; y < top + TIT_GROUND_BLOCK; ++y) {
                still &= maps->like_up[y * maps->words + i];
            }
            for (uint32_t y = top; y < top + TIT_GROUND_BLOCK; ++y) {
                const uint64_t links = maps->like_left[y * maps->words + i];
                const uint64_t low = ((uint32_t)links == UINT32_MAX) ? UINT32_MAX : 0U;
                const uint64_t high = (links >> 32U == UINT32_MAX) ? UINT64_C(0xFFFFFFFF00000000) : 0U;
                CHECK(((still | low | high) & ~maps->ground[y * maps->words + i]) == 0U);
            }
        }
    }
}

/* All pixels that are not ground lie in marks, and with those between them of the same colour nothing else does. */
static void check_marks(const tit_view *v, const tit_maps *maps, const tit_band *band) {
    for (uint32_t y = 0; y < v->height; ++y) {
        uint32_t x = 0;
        for (uint32_t i = tit_band_marks(band, y); i < band->mark_ends[y]; ++i) {
            const tit_mark *m = &band->marks[i];
            uint32_t ink = 0;
            for (; x < m->x; ++x) {
                CHECK(is_ground(maps, x, y));
            }
            for (; x < m->end; ++x) {
                ink += is_ground(maps, x, y) ? 0U : 1U;
                CHECK(!is_ground(maps, x, y) || tit_view_pixel(v, x, y) == m->base);
            }
            CHECK(ink == m->ink && !is_ground(maps, m->x, y) && !is_ground(maps, m->end - 1U, y));
        }
        for (; x < v->width; ++x) {
            CHECK(is_ground(maps, x, y));
        }
    }
}

/* Compares a word with its marks, read one by one, and its columns with those of the same cells elsewhere. */
static void check_word(const tit_words *found, uint32_t index, const tit_band *band) {
    const tit_word *w = &found->words[index];
    const size_t size = (size_t)w->width * w->height;
    uint32_t *cells = calloc(size + TIT_CELLS_BEHIND, sizeof *cells);
    tit_column *columns = malloc(w->width * sizeof *columns);
    tit_powers *powers = malloc(sizeof *powers);
    CHECK(cells != NULL && columns != NULL && powers != NULL);
    for (uint32_t y = w->y; y < w->y + w->height; ++y) {
        for (uint32_t i = tit_band_marks(band, y); i < band->mark_ends[y]; ++i) {
            const tit_mark *m = &band->marks[i];
            for (uint32_t x = m->x; m->word == index && x < m->end; ++x) {
                const uint32_t pixel = tit_spread_pixel(tit_view_pixel(found->view, x, y));
                cells[(size_t)(y - w->y) * w->width + x - w->x] =
                    tit_spread_difference(pixel, tit_spread_pixel(m->base));
            }
        }
    }
    CHECK(memcmp(cells, found->cells + w->cells, size * sizeof *cells) == 0);
    tit_word alone = *w;
    alone.cells = 0;
    alone.columns = 0;
    tit_set_powers(powers);
    tit_read_columns(&(tit_words){.cells = cells, .columns = columns}, &alone, powers);
    for (uint32_t x = 0; x < w->width; ++x) {
        const tit_column *c = &found->columns[w->columns + x];
        uint32_t top = 0;
        uint32_t end = 0;
        uint32_t ink = 0;
        for (uint32_t y = 0; y < w->height; ++y) {
            if (cells[(size_t)y * w->width + x] != 0U) {
                top = (ink == 0U) ? y : top;
                end = y + 1U;
                ink += 1U;
            }
        }
        CHECK(c->top == top && c->end == end && c->ink == ink && c->hash == columns[x].hash);
    }
    free(powers);
    free(columns);
    free(cells);
}

/* Returns how many words were compared. */
static uint32_t check_page(tit_pool *pool, uint32_t seed) {
    uint32_t random = seed * 2654435761U + 1U;
    tit_view v = {
        .width = 1U + next_random(&random) % MOST_WIDTH,
        .height = 1U + next_random(&random) % MOST_HEIGHT,
        .bytes = 3U + seed % 2U,
        .ignored = 0xFF000000U,
    };
    uint8_t *pixels = draw_marks(&v, &random);
    v.pixels = pixels;
    tit_maps maps;
    find_maps(&maps, &v);
    check_ground(&maps);
    tit_band band = {.rows = v.height};
    CHECK(tit_read_band(&band, &v, &maps, &(tit_regions){0}, &(tit_grid){0}));
    check_marks(&v, &maps, &band);
    tit_words found = {0};
    CHECK(tit_find_words(&found, pool, &band, 1U, &v, &maps, NULL));
    uint32_t compared = 0;
    for (uint32_t i = 0; !found.is_tangled && i < found.count; ++i) {
        if (found.words[i].taken && found.words[i].tiles == 0U) {
            check_word(&found, i, &band);
            compared += 1U;
        }
    }
    tit_free_words(&found);
    tit_free_band(&band);
    free(maps.like_left);
    free(maps.like_up);
    free(maps.ground);
    free(pixels);
    return compared;
}

/* Copies stand for the numbers that they replace, one behind the other, and are found where much is repeated. */
static void check_copies(uint32_t count, uint32_t period) {
    uint32_t *numbers = malloc((count + 1U) * sizeof *numbers);
    uint32_t *spent = malloc((count + 1U) * sizeof *spent);
    CHECK(numbers != NULL && spent != NULL);
    uint32_t random = count + period;
    for (uint32_t i = 0; i < count; ++i) {
        const bool is_new = i < period || next_random(&random) % 50U == 0U;
        numbers[i] = is_new ? next_random(&random) % 1000U : numbers[i - period];
        spent[i] = i * 8U * TIT_COST_BIT;
    }
    spent[count] = count * 8U * TIT_COST_BIT;
    tit_copies copies = {0};
    CHECK(tit_find_copies(&copies, numbers, spent, count, count > 16384U));
    uint32_t at = 0;
    uint32_t copied = 0;
    for (size_t i = 0; i < copies.count; ++i) {
        const tit_copy *c = &copies.items[i];
        CHECK(c->at >= at && c->length >= 4U && c->length <= count - c->at && c->distance > 0U && c->distance <= c->at);
        for (uint32_t k = c->at; k < c->at + c->length; ++k) {
            CHECK(numbers[k] == numbers[k - c->distance]);
        }
        at = c->at + c->length;
        copied += c->length;
    }
    CHECK(count < 4U * period || copied > count / 2U);
    tit_drop(copies.items);
    free(spent);
    free(numbers);
}

int main(void) {
    tit_pool *pool = tit_pool_open(1U, 1U, NULL);
    CHECK(pool != NULL);
    uint32_t compared = 0;
    for (uint32_t seed = 0; seed < PAGES; ++seed) {
        compared += check_page(pool, seed);
    }
    CHECK(compared > 10U * PAGES);
    tit_pool_close(pool);
    for (uint32_t count = 0; count < 40U; ++count) {
        check_copies(count, 5U);
    }
    check_copies(5000U, 37U);
    check_copies(16384U, 1000U);
    check_copies(65536U, 1000U);
    return 0;
}
