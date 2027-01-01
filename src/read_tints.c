#include "read_tints.h"

#include "cpu.h"
#include "read_header.h"
#include "read_streams.h"

enum {
    PLACES = 4, /* of a pixel */
};

static tit_tints open_tints(tit_guard *guard, uint32_t count) {
    tit_tints t = {.low = tit_guard_calloc(guard, 2U * ((size_t)count + 1U), sizeof *t.low)};
    t.high = (t.low != NULL) ? t.low + count + 1U : NULL;
    return t;
}

void tit_tints_close(tit_guard *guard, tit_tints *tints) {
    tit_guard_free(guard, tints->low);
    *tints = (tit_tints){0};
}

/* Adds one place of all pixels to the tints. What does not fit into 16 bits leaves bits in the sum that it gives. */
static inline __attribute__((always_inline)) uint32_t add_ink(const int32_t *restrict from, uint32_t count,
                                                              uint32_t place, uint32_t *restrict low,
                                                              uint32_t *restrict high) {
    uint32_t lost = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = (uint32_t)from[i];
        lost |= (v + (1U << 15U)) >> 16U;
        low[i] |= (v & UINT8_MAX) << (8U * place);
        high[i] |= (v >> 8U & UINT8_MAX) << (8U * place);
    }
    return lost;
}

static inline __attribute__((always_inline)) void add_bytes(const int32_t *restrict from, uint32_t count,
                                                            uint32_t place, uint32_t *restrict low) {
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t least = (from[i] < 0) ? 0 : from[i];
        low[i] |= (uint32_t)((least > UINT8_MAX) ? UINT8_MAX : least) << (8U * place);
    }
}

static inline __attribute__((always_inline)) uint32_t join_bits(const uint32_t *of, uint32_t count) {
    uint32_t bits = 0;
    for (uint32_t i = 0; i < count; ++i) {
        bits |= of[i];
    }
    return bits;
}

/* Gives what does not fit. Places without a plane keep what stands there. */
static inline __attribute__((always_inline)) uint32_t mix_planes(const tit_plane *palette, const tit_tint_kind *kind,
                                                                 tit_tints *t) {
    const uint32_t count = palette->width;
    uint32_t lost = 0;
    for (uint32_t k = 0; k < PLACES; ++k) {
        const int32_t plane = kind->planes[k];
        const int32_t *from = (plane == TIT_NO_ALPHA) ? NULL : palette->data + (size_t)plane * palette->stride;
        if (from == NULL) {
            continue;
        }
        if (kind->is_ink) {
            lost |= add_ink(from, count, k, t->low, t->high);
        } else {
            add_bytes(from, count, k, t->low);
        }
    }
    if (join_bits(t->high, count) == 0U) {
        t->high = NULL;
    }
    return lost;
}

#if TIT_X86
TIT_AVX2 static uint32_t mix_planes_avx2(const tit_plane *palette, const tit_tint_kind *kind, tit_tints *t) {
    return mix_planes(palette, kind, t);
}
#endif

/* Pixels that are seen have full alpha where there is none. */
static void fill_up(const tit_tint_kind *kind, uint32_t count, tit_tints *t) {
    for (uint32_t k = 0; k < PLACES && !kind->is_ink; ++k) {
        for (uint32_t i = 0; i < count && kind->planes[k] == TIT_NO_ALPHA; ++i) {
            t->low[i] |= (uint32_t)UINT8_MAX << (8U * k);
        }
    }
}

tit_tints tit_tints_mix(tit_guard *guard, const tit_plane *palette, const tit_tint_kind *kind) {
    tit_tints t = open_tints(guard, palette->width);
    if (t.low == NULL) {
        return t;
    }
    fill_up(kind, palette->width, &t);
    uint32_t lost = 0;
#if TIT_X86
    if (tit_cpu_has_avx2()) {
        lost = mix_planes_avx2(palette, kind, &t);
    } else
#endif
    {
        lost = mix_planes(palette, kind, &t);
    }
    if (lost != 0U) {
        tit_tints_close(guard, &t);
    }
    return t;
}

tit_tints tit_tints_mix_lane(tit_guard *guard, const int16_t *palette, size_t row, uint32_t count,
                             const tit_tint_kind *kind) {
    tit_tints t = open_tints(guard, count);
    if (t.low == NULL) {
        return t;
    }
    fill_up(kind, count, &t);
    uint32_t any = 0;
    for (uint32_t k = 0; k < PLACES; ++k) {
        if (kind->planes[k] == TIT_NO_ALPHA) {
            continue;
        }
        const int16_t *from = palette + (size_t)kind->planes[k] * row;
        for (size_t i = 0; i < count; ++i) {
            const int32_t v = from[i * TIT_LANES];
            const int32_t seen = (v < 0) ? 0 : (v > UINT8_MAX) ? UINT8_MAX : v;
            t.low[i] |= ((uint32_t)(kind->is_ink ? v : seen) & UINT8_MAX) << (8U * k);
            t.high[i] |= ((uint32_t)v >> 8U & UINT8_MAX) << (8U * k);
            any |= (uint32_t)v >> 8U;
        }
    }
    if (any == 0U || !kind->is_ink) {
        t.high = NULL;
    }
    return t;
}

tit_tints tit_tints_pick(tit_guard *guard, const tit_tints *from, const int32_t *places, uint32_t count) {
    if (from->low == NULL) {
        return (tit_tints){0};
    }
    tit_tints t = open_tints(guard, count);
    for (uint32_t i = 0; t.low != NULL && i < count; ++i) {
        t.low[i] = from->low[places[i]];
        t.high[i] = (from->high != NULL) ? from->high[places[i]] : 0U;
    }
    t.high = (from->high != NULL) ? t.high : NULL;
    return t;
}
