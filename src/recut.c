#include "recut.h"

#include <string.h>

#include "memory.h"

static uint32_t parts_of(uint32_t height, uint32_t rows) {
    return (height - 1U) / rows + 1U;
}

/* The parts of a piece that a cut from it touches. */
static uint32_t parts_touched(const tit_matches *m, const tit_cut *cut, tit_sheet_kind kind, uint32_t rows) {
    return (m->pieces[cut->piece].sheet == kind) ? parts_of(cut->y % rows + cut->height, rows) : 1U;
}

uint64_t tit_recut_places(const tit_matches *m, tit_sheet_kind kind, uint32_t rows) {
    uint64_t more = 0;
    for (uint32_t i = 0; i < m->cut_count; ++i) {
        more += (uint64_t)(parts_touched(m, &m->cuts[i], kind, rows) - 1U) * m->cuts[i].uses;
    }
    return more;
}

/* What takes the place of the lists, and where the parts of each old item begin in it. */
typedef struct recut {
    tit_matches to;
    uint32_t *second; /* for each piece, the number of its second part */
    uint32_t *first; /* for each cut, that of its first part, and the end */
} recut;

static void count_parts(recut *r, const tit_matches *m, tit_sheet_kind kind, uint32_t rows) {
    r->to.piece_count = m->piece_count;
    for (uint32_t i = 0; i < m->piece_count; ++i) {
        r->second[i] = r->to.piece_count;
        r->to.piece_count += (m->pieces[i].sheet == kind) ? parts_of(m->pieces[i].height, rows) - 1U : 0U;
    }
    for (uint32_t i = 0; i < m->cut_count; ++i) {
        const uint32_t parts = parts_touched(m, &m->cuts[i], kind, rows);
        r->first[i] = r->to.cut_count;
        r->to.cut_count += parts;
        r->to.place_count += parts * m->cuts[i].uses;
    }
    r->first[m->cut_count] = r->to.cut_count;
}

static void cut_pieces(const recut *r, const tit_matches *m, tit_sheet_kind kind, uint32_t rows) {
    memcpy(r->to.pieces, m->pieces, m->piece_count * sizeof *m->pieces);
    for (uint32_t i = 0; i < m->piece_count; ++i) {
        const tit_piece *whole = &m->pieces[i];
        for (uint32_t y = 0; whole->sheet == kind && y < whole->height; y += rows) {
            tit_piece *part = &r->to.pieces[(y == 0U) ? i : r->second[i] + y / rows - 1U];
            *part = *whole;
            part->y += y;
            part->height = (whole->height - y < rows) ? whole->height - y : rows;
        }
    }
}

static void cut_cuts(const recut *r, const tit_matches *m, uint32_t rows) {
    for (uint32_t i = 0; i < m->cut_count; ++i) {
        const tit_cut *whole = &m->cuts[i];
        if (r->first[i + 1U] - r->first[i] == 1U && r->second[whole->piece] == r->second[whole->piece + 1U]) {
            r->to.cuts[r->first[i]] = *whole;
            continue;
        }
        uint32_t y = whole->y;
        for (uint32_t k = r->first[i]; k < r->first[i + 1U]; ++k) {
            const uint32_t end = whole->y + whole->height;
            const uint32_t next = (y / rows + 1U) * rows;
            tit_cut *part = &r->to.cuts[k];
            *part = *whole;
            part->piece = (y < rows) ? whole->piece : r->second[whole->piece] + y / rows - 1U;
            part->y = y % rows;
            part->height = ((end < next) ? end : next) - y;
            y += part->height;
        }
    }
}

static void cut_places(const recut *r, const tit_matches *m) {
    tit_place *to = r->to.places;
    for (uint32_t i = 0; i < m->place_count; ++i) {
        tit_place place = m->places[i];
        const uint32_t cut = place.cut;
        for (uint32_t k = r->first[cut]; k < r->first[cut + 1U]; ++k) {
            place.cut = k;
            *to++ = place;
            place.y += r->to.cuts[k].height;
        }
    }
}

bool tit_recut(tit_matches *parts, const tit_matches *m, tit_sheet_kind kind, uint32_t rows) {
    recut r = {
        .second = tit_new((m->piece_count + 1U) * sizeof *r.second),
        .first = tit_new((m->cut_count + 1U) * sizeof *r.first),
    };
    bool ok = r.second != NULL && r.first != NULL;
    if (ok) {
        count_parts(&r, m, kind, rows);
        r.second[m->piece_count] = r.to.piece_count;
        r.to.map_area = m->map_area;
        r.to.piece_capacity = r.to.piece_count;
        r.to.cut_capacity = r.to.cut_count;
        r.to.place_capacity = r.to.place_count;
        r.to.pieces = tit_new((r.to.piece_count + 1U) * sizeof *r.to.pieces);
        r.to.cuts = tit_new((r.to.cut_count + 1U) * sizeof *r.to.cuts);
        r.to.places = tit_new((r.to.place_count + 1U) * sizeof *r.to.places);
        ok = r.to.pieces != NULL && r.to.cuts != NULL && r.to.places != NULL;
    }
    if (ok) {
        cut_pieces(&r, m, kind, rows);
        cut_cuts(&r, m, rows);
        cut_places(&r, m);
        *parts = r.to;
    } else {
        tit_free_matches(&r.to);
    }
    tit_drop(r.second);
    tit_drop(r.first);
    return ok;
}
