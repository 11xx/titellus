#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "join.h"
#include "memory.h"

/* Joins the letters of lines that are made up, and compares what the patches show before and after. */
enum {
    WIDTH = 600,
    HEIGHT = 200,
    LINE_HEIGHT = 25,
    PIECES = 24,
    CUTS = 2 * PIECES, /* each piece as a whole, and a part of it */
    PLACES = 1024,
    PAGES = 60,
};

typedef struct page {
    tit_piece pieces[PIECES];
    tit_cut cuts[CUTS];
    tit_place places[PLACES];
    tit_matches matches;
} page;

static uint32_t next(uint32_t *state) {
    *state = *state * 1664525U + 1013904223U;
    return *state >> 16U;
}

static bool put(page *p, uint32_t cut, uint32_t x, uint32_t y) {
    if (x + p->cuts[cut].width > WIDTH || p->matches.place_count == PLACES) {
        return false;
    }
    p->places[p->matches.place_count++] = (tit_place){.cut = cut, .x = x, .y = y};
    p->cuts[cut].uses += 1U;
    return true;
}

/* Pieces of any size, some of them of another class or on another sheet. */
static void make_pieces(page *p, uint32_t *state) {
    memset(p, 0, sizeof *p);
    for (uint32_t i = 0; i < PIECES; ++i) {
        const uint32_t width = next(state) % 12U + 2U;
        const uint32_t height = next(state) % 16U + 1U;
        const uint32_t half = width / 2U;
        const bool is_first = next(state) % 2U == 0U;
        p->pieces[i] = (tit_piece){
            .width = width,
            .height = height,
            .sheet = (next(state) % 8U == 0U) ? TIT_PHOTOS : TIT_LETTERS,
            .pixel_class = (next(state) % 4U == 0U) ? 1U : 0U,
        };
        p->cuts[i] = (tit_cut){.piece = i, .width = width, .height = height};
        p->cuts[PIECES + i] =
            (tit_cut){.piece = i, .x = is_first ? 0U : half, .width = is_first ? half : width - half, .height = height};
    }
    p->matches = (tit_matches){
        .pieces = p->pieces,
        .piece_count = PIECES,
        .cuts = p->cuts,
        .cut_count = CUTS,
        .places = p->places,
    };
}

/* Lines of words that come again and again, and of letters in any order. */
static void write_lines(page *p, uint32_t *state) {
    enum { WORDS = 5, LETTERS = 4 };
    uint32_t words[WORDS][LETTERS];
    for (uint32_t i = 0; i < WORDS * LETTERS; ++i) {
        words[i / LETTERS][i % LETTERS] = next(state) % CUTS;
    }
    for (uint32_t y = 0; y + LINE_HEIGHT <= HEIGHT; y += LINE_HEIGHT) {
        for (uint32_t x = next(state) % 20U; x < WIDTH;) {
            const uint32_t *word = words[next(state) % WORDS];
            const bool is_word = next(state) % 4U != 0U;
            for (uint32_t k = 0; k < LETTERS; ++k) {
                const uint32_t cut = is_word ? word[k] : next(state) % CUTS;
                if (!put(p, cut, x, y + cut % 8U)) {
                    return;
                }
                x += p->cuts[cut].width + k % 3U;
            }
            x += 6U;
        }
    }
}

/* Adds up on the page which pixels of which pieces are shown where. offsets is null when no pieces are joined. */
static void show(const page *p, const tit_joined *j, const tit_cut *cuts, const tit_place *places, uint32_t count,
                 uint64_t *shown) {
    memset(shown, 0, (size_t)WIDTH * HEIGHT * sizeof *shown);
    for (uint32_t i = 0; i < count; ++i) {
        const tit_cut *cut = &cuts[places[i].cut];
        for (uint32_t k = 0; k < PIECES; ++k) {
            const bool is_joined = j != NULL && j->heads[k] == j->heads[cut->piece];
            if (k != cut->piece && !is_joined) {
                continue;
            }
            /* Where the piece begins in the box of the cut, which can be outside. */
            const uint32_t left = ((j != NULL) ? j->offsets[k].x - j->offsets[cut->piece].x : 0U) - cut->x;
            const uint32_t top = ((j != NULL) ? j->offsets[k].y - j->offsets[cut->piece].y : 0U) - cut->y;
            for (uint32_t at = 0; at < p->pieces[k].width * p->pieces[k].height; ++at) {
                const uint32_t x = left + at % p->pieces[k].width;
                const uint32_t y = top + at / p->pieces[k].width;
                if (x < cut->width && y < cut->height) {
                    CHECK(places[i].x + x < WIDTH && places[i].y + y < HEIGHT);
                    shown[(size_t)(places[i].y + y) * WIDTH + places[i].x + x] +=
                        ((uint64_t)k * 1024U + at + 1U) * UINT64_C(0x9E3779B97F4A7C15);
                }
            }
        }
    }
}

static void check_page(const page *p, const tit_joined *j) {
    uint64_t *before = malloc(2U * (size_t)WIDTH * HEIGHT * sizeof *before);
    CHECK(before != NULL);
    uint64_t *after = before + (size_t)WIDTH * HEIGHT;
    show(p, NULL, p->cuts, p->places, p->matches.place_count, before);
    show(p, j, j->cuts, j->places, j->place_count, after);
    CHECK(memcmp(before, after, (size_t)WIDTH * HEIGHT * sizeof *before) == 0);
    free(before);
    uint32_t uses = 0;
    for (uint32_t i = 0; i < j->cut_count; ++i) {
        uses += j->cuts[i].uses;
    }
    CHECK(uses == j->place_count);
    for (uint32_t i = 0; i < PIECES; ++i) {
        const uint32_t head = j->heads[i];
        CHECK(p->pieces[i].pixel_class == p->pieces[head].pixel_class && p->pieces[i].sheet == p->pieces[head].sheet);
        CHECK(j->offsets[i].x + p->pieces[i].width <= j->sizes[head].x);
        CHECK(j->offsets[i].y + p->pieces[i].height <= j->sizes[head].y);
        CHECK(j->sizes[head].x <= TIT_MAX_PIECE_WIDTH);
    }
}

/* Two letters that always stand beside each other are shown by one patch, whichever of them is higher. */
static void check_pair(uint32_t second_y) {
    static page p;
    uint32_t state = 1;
    make_pieces(&p, &state);
    for (uint32_t i = 0; i < 2U; ++i) {
        p.pieces[i] = (tit_piece){.width = 5, .height = 9, .sheet = TIT_LETTERS};
        p.cuts[i] = (tit_cut){.piece = i, .width = 5, .height = 9};
    }
    for (uint32_t i = 0; i < 3U; ++i) {
        CHECK(put(&p, 1U, 10U + 50U * i, 20U) && put(&p, 0U, 16U + 50U * i, second_y));
    }
    tit_joined j;
    CHECK(tit_join_letters(&j, &p.matches));
    check_page(&p, &j);
    CHECK(j.place_count == 3U && j.heads[0] == 1U && j.heads[1] == 1U);
    CHECK(j.sizes[1].x == 11U && j.sizes[1].y == 11U);
    CHECK(j.cuts[j.places[0].cut].width == 11U && j.cuts[j.places[0].cut].height == 11U);
    tit_free_joined(&j);
}

int main(void) {
    static page p;
    uint32_t fewer = 0;
    check_pair(18U);
    check_pair(22U);
    for (uint32_t i = 0; i < PAGES; ++i) {
        uint32_t state = i;
        make_pieces(&p, &state);
        if (i > 0U) { /* the first page is empty */
            write_lines(&p, &state);
        }
        tit_joined j;
        CHECK(tit_join_letters(&j, &p.matches));
        check_page(&p, &j);
        fewer += (j.place_count < p.matches.place_count) ? 1U : 0U;
        tit_free_joined(&j);
    }
    CHECK(fewer > PAGES / 2);
    return 0;
}
