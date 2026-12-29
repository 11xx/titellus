#include "read_lanes.h"
#include "read_numbers.h"
#include "read_pairs.h"

#if TIT_X86

enum {
    LANES = TIT_LANES,
    COLUMNS = TIT_LANE_COLUMNS,
    SPAN = 256, /* columns that are sorted at once */
    LUMA = 13, /* the two colour transforms that this library writes */
    GREEN = 31,
};

/* In both halves, rows of eight numbers become columns. */
TIT_LANE_INLINE void turn_block(__m256i v[LANES]) {
    const __m256i a0 = _mm256_unpacklo_epi16(v[0], v[1]);
    const __m256i a1 = _mm256_unpackhi_epi16(v[0], v[1]);
    const __m256i a2 = _mm256_unpacklo_epi16(v[2], v[3]);
    const __m256i a3 = _mm256_unpackhi_epi16(v[2], v[3]);
    const __m256i a4 = _mm256_unpacklo_epi16(v[4], v[5]);
    const __m256i a5 = _mm256_unpackhi_epi16(v[4], v[5]);
    const __m256i a6 = _mm256_unpacklo_epi16(v[6], v[7]);
    const __m256i a7 = _mm256_unpackhi_epi16(v[6], v[7]);
    const __m256i b0 = _mm256_unpacklo_epi32(a0, a2);
    const __m256i b1 = _mm256_unpackhi_epi32(a0, a2);
    const __m256i b2 = _mm256_unpacklo_epi32(a1, a3);
    const __m256i b3 = _mm256_unpackhi_epi32(a1, a3);
    const __m256i b4 = _mm256_unpacklo_epi32(a4, a6);
    const __m256i b5 = _mm256_unpackhi_epi32(a4, a6);
    const __m256i b6 = _mm256_unpacklo_epi32(a5, a7);
    const __m256i b7 = _mm256_unpackhi_epi32(a5, a7);
    v[0] = _mm256_unpacklo_epi64(b0, b4);
    v[1] = _mm256_unpackhi_epi64(b0, b4);
    v[2] = _mm256_unpacklo_epi64(b1, b5);
    v[3] = _mm256_unpackhi_epi64(b1, b5);
    v[4] = _mm256_unpacklo_epi64(b2, b6);
    v[5] = _mm256_unpackhi_epi64(b2, b6);
    v[6] = _mm256_unpacklo_epi64(b3, b7);
    v[7] = _mm256_unpackhi_epi64(b3, b7);
}

/* Undoes a colour transform for sixteen pixels of 16 bits a channel. */
TIT_LANE_INLINE void undo_colour(uint32_t type, __m256i v[TIT_LANE_CHANNELS]) {
    __m256i a = v[0];
    __m256i b = v[1];
    __m256i c = v[2];
    const uint32_t kind = type % 7U;
    if (kind == 6U) {
        const __m256i rest = _mm256_sub_epi16(a, _mm256_srai_epi16(c, 1));
        const __m256i third = _mm256_sub_epi16(rest, _mm256_srai_epi16(b, 1));
        a = _mm256_add_epi16(third, b);
        b = _mm256_add_epi16(c, rest);
        c = third;
    } else {
        c = ((kind & 1U) != 0U) ? _mm256_add_epi16(c, a) : c;
        if (kind >> 1U == 1U) {
            b = _mm256_add_epi16(b, a);
        } else if (kind >> 1U == 2U) {
            b = _mm256_add_epi16(b, _mm256_srai_epi16(_mm256_add_epi16(a, c), 1));
        }
    }
    const uint32_t order = type / 7U;
    v[order % 3U] = a;
    v[(order + 1U + order / 3U) % 3U] = b;
    v[(order + 2U - order / 3U) % 3U] = c;
}

/* Sixteen pixels of 16 bits a channel, four in each vector. */
TIT_LANE_INLINE void join_channels(const __m256i v[TIT_LANE_CHANNELS], __m256i pixels[4]) {
    const __m256i low0 = _mm256_unpacklo_epi16(v[0], v[1]);
    const __m256i high0 = _mm256_unpackhi_epi16(v[0], v[1]);
    const __m256i low1 = _mm256_unpacklo_epi16(v[2], v[3]);
    const __m256i high1 = _mm256_unpackhi_epi16(v[2], v[3]);
    const __m256i first = _mm256_unpacklo_epi32(low0, low1);
    const __m256i second = _mm256_unpackhi_epi32(low0, low1);
    const __m256i third = _mm256_unpacklo_epi32(high0, high1);
    const __m256i fourth = _mm256_unpackhi_epi32(high0, high1);
    pixels[0] = _mm256_permute2x128_si256(first, second, 0x20);
    pixels[1] = _mm256_permute2x128_si256(third, fourth, 0x20);
    pixels[2] = _mm256_permute2x128_si256(first, second, 0x31);
    pixels[3] = _mm256_permute2x128_si256(third, fourth, 0x31);
}

/* Writes sixteen pixels of 3 or 4 bytes, from their first two bytes and their last two. */
TIT_LANE_INLINE void put_halves(uint8_t *to, uint32_t pixel_bytes, __m256i low, __m256i high) {
    __m256i even = _mm256_unpacklo_epi16(low, high); /* the first four pixels of each half */
    __m256i odd = _mm256_unpackhi_epi16(low, high);
    __m128i *place = (__m128i *)(void *)to;
    if (pixel_bytes == 4U) {
        _mm256_storeu_si256((__m256i *)(void *)place, _mm256_permute2x128_si256(even, odd, 0x20));
        _mm256_storeu_si256((__m256i *)(void *)place + 1, _mm256_permute2x128_si256(even, odd, 0x31));
        return;
    }
    const __m256i order =
        _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1));
    even = _mm256_shuffle_epi8(even, order);
    odd = _mm256_shuffle_epi8(odd, order);
    const __m128i third = _mm256_extracti128_si256(even, 1);
    const __m128i last = _mm_alignr_epi8(_mm256_extracti128_si256(odd, 1), _mm_slli_si128(third, 4), 12);
    /* Each one ends in four bytes that the next one writes again. */
    _mm_storeu_si128(place, _mm256_castsi256_si128(even));
    _mm_storeu_si128((__m128i *)(void *)(to + 12), _mm256_castsi256_si128(odd));
    _mm_storeu_si128((__m128i *)(void *)(to + 24), third);
    _mm_storeu_si128(place + 2, last);
}

/* Bytes of samples, with those of the first two channels side by side, and those of the others. */
TIT_LANE_INLINE void join_bytes(const __m256i v[TIT_LANE_CHANNELS], __m256i *low, __m256i *high) {
    const __m256i pairs0 = _mm256_packus_epi16(v[0], v[2]);
    const __m256i pairs1 = _mm256_packus_epi16(v[1], v[3]);
    *low = _mm256_unpacklo_epi8(pairs0, pairs1);
    *high = _mm256_unpackhi_epi8(pairs0, pairs1);
}

/* Puts sixteen pixels of the columns from x on where they belong, as far as they lie on the part, as bytes. */
TIT_LANE_INLINE void put_bytes(const tit_lane_target *t, uint32_t x, uint32_t y, __m256i low, __m256i high) {
    const uint32_t step = t->pixel_bytes;
    const uint32_t last = t->part.left + t->part.width;
    uint8_t *row = t->bytes + ((ptrdiff_t)y - t->part.top) * t->bytes_stride;
    if (x >= t->part.left && x + COLUMNS <= last) {
        put_halves(row + (size_t)(x - t->part.left) * step, step, low, high);
        return;
    }
    if (x >= last || x + COLUMNS <= t->part.left) {
        return;
    }
    const uint32_t from = (t->part.left > x) ? t->part.left - x : 0U;
    const uint32_t to = (last - x < COLUMNS) ? last - x : (uint32_t)COLUMNS;
    uint8_t packed[COLUMNS * 4];
    put_halves(packed, step, low, high);
    memcpy(row + (size_t)(x + from - t->part.left) * step, packed + (size_t)from * step, (size_t)(to - from) * step);
}

/* The same for mixed samples. */
TIT_LANE_INLINE void put_mixed(const tit_lane_target *t, uint32_t x, uint32_t y, const __m256i v[TIT_LANE_CHANNELS]) {
    const uint32_t from = (t->part.left > x) ? t->part.left - x : 0U;
    const uint32_t end = t->part.left + t->part.width - x;
    const uint32_t to = (end < COLUMNS) ? end : (uint32_t)COLUMNS;
    const ptrdiff_t column = (ptrdiff_t)x + from - t->part.left;
    const ptrdiff_t row = (ptrdiff_t)y - t->part.top;
    __m256i pixels[4];
    int16_t *place = t->mixed + row * t->mixed_stride + column * 4;
    join_channels(v, pixels);
    if (to - from == COLUMNS) {
#pragma GCC unroll 4
        for (uint32_t i = 0; i < 4U; ++i) {
            _mm256_storeu_si256((__m256i *)(void *)place + i, pixels[i]);
        }
        return;
    }
    memcpy(place, (const int16_t *)(const void *)pixels + (size_t)from * 4U, (size_t)(to - from) * 8U);
}

/* Samples of a part of a row, those of each lane together. */
typedef int16_t lane_rows[TIT_LANE_CHANNELS][LANES][SPAN];

/* Sorts a row of eight lanes from first on, for columns from x up to but without end. */
TIT_LANE_INLINE void sort_row(const tit_lane_batch *b, const int16_t *const channels[], uint32_t count, uint32_t first,
                              uint32_t x, uint32_t end, lane_rows rows) {
    const size_t lanes = b->lanes;
    for (uint32_t c = 0; c < count; ++c) {
        const int16_t *from = channels[c] + first;
        for (uint32_t at = x; at < end; at += COLUMNS) {
            __m256i v[LANES];
            for (uint32_t i = 0; i < LANES; ++i) {
                const __m128i near = _mm_loadu_si128((const __m128i *)(const void *)(from + (at + i) * lanes));
                const __m128i *far = (const __m128i *)(const void *)(from + (at + i + LANES) * lanes);
                v[i] = _mm256_inserti128_si256(_mm256_castsi128_si256(near), _mm_loadu_si128(far), 1);
            }
            turn_block(v);
            for (uint32_t i = 0; i < LANES; ++i) {
                _mm256_storeu_si256((__m256i *)(void *)&rows[c][i][at - x], v[i]);
            }
        }
    }
}

/* Finishes the pixels of a lane in a sorted row. */
TIT_LANE_INLINE void store_lane(const tit_lane_target *t, uint32_t type, uint32_t channels, uint32_t lane, uint32_t x,
                                uint32_t end, uint32_t y, lane_rows rows) {
    const __m256i filling = _mm256_set1_epi16((t->mixed != NULL) ? 0 : 255);
    const uint32_t last = t->part.left + t->part.width;
    for (uint32_t at = x; at < end && at < last; at += COLUMNS) {
        if (at + COLUMNS <= t->part.left) {
            continue;
        }
        __m256i v[TIT_LANE_CHANNELS];
        for (uint32_t c = 0; c < channels; ++c) {
            v[c] = _mm256_loadu_si256((const __m256i *)(const void *)&rows[c][lane][at - x]);
        }
        if (type != 0U) {
            undo_colour(type, v);
        }
        __m256i ordered[TIT_LANE_CHANNELS];
        for (uint32_t i = 0; i < 4U; ++i) {
            ordered[i] = (t->planes[i] == TIT_NO_ALPHA) ? filling : v[t->planes[i]];
        }
        if (t->mixed != NULL) {
            put_mixed(t, at, y, ordered);
            continue;
        }
        __m256i low;
        __m256i high;
        join_bytes(ordered, &low, &high);
        put_bytes(t, at, y, low, high);
    }
}

/* Rows of sixteen numbers become columns. */
TIT_LANE_INLINE void turn_square(__m256i v[COLUMNS]) {
    __m256i near[LANES];
    __m256i far[LANES];
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        near[i] = v[i];
        far[i] = v[i + LANES];
    }
    turn_block(near);
    turn_block(far);
#pragma GCC unroll 8
    for (uint32_t i = 0; i < LANES; ++i) {
        v[i] = _mm256_permute2x128_si256(near[i], far[i], 0x20);
        v[i + LANES] = _mm256_permute2x128_si256(near[i], far[i], 0x31);
    }
}

/* Which of the two colour transforms that this library writes sixteen lanes have. */
typedef struct lane_colours {
    __m256i is_luma; /* all bits of the lanes that have that one */
    bool has_luma;
    bool has_green;
} lane_colours;

/* False when a lane has another one. */
TIT_AVX2 static bool find_colours(const tit_lane_batch *b, lane_colours *colours) {
    uint16_t is_luma[TIT_MOST_LANES] = {0};
    *colours = (lane_colours){.has_luma = false};
    for (uint32_t i = 0; i < b->count; ++i) {
        const uint32_t type = b->colour_types[i];
        if (b->done[i] && type != LUMA && type != GREEN) {
            return false;
        }
        is_luma[i] = (type == LUMA) ? UINT16_MAX : 0U;
        colours->has_luma = colours->has_luma || (b->done[i] && type == LUMA);
        colours->has_green = colours->has_green || (b->done[i] && type == GREEN);
    }
    colours->is_luma = _mm256_loadu_si256((const __m256i *)(const void *)is_luma);
    return true;
}

/* Undoes the transform of each of sixteen lanes, for one pixel. */
TIT_LANE_INLINE void undo_colours(__m256i is_luma, bool has_luma, bool has_green, __m256i v[TIT_LANE_CHANNELS]) {
    __m256i luma[TIT_LANE_CHANNELS] = {v[0], v[1], v[2]};
    if (has_luma) {
        undo_colour(LUMA, luma);
    }
    if (has_green) {
        undo_colour(GREEN, v);
    }
#pragma GCC unroll 3
    for (uint32_t c = 0; c < 3U && has_luma; ++c) {
        v[c] = has_green ? _mm256_blendv_epi8(v[c], luma[c], is_luma) : luma[c];
    }
}

/* Writes a row of sixteen lanes with three channels as bytes, sixteen columns of all of them at a time. */
TIT_LANE_INLINE void store_squares(const tit_lane_batch *b, const int16_t *const rows[], const tit_lane_target *targets,
                                   uint32_t y, __m256i is_luma, bool has_luma, bool has_green) {
    const int16_t *const from[3] = {rows[0], rows[1], rows[2]};
    for (size_t x = 0; x < b->width; x += COLUMNS) {
        __m256i low[COLUMNS];
        __m256i high[COLUMNS];
#pragma GCC unroll 16
        for (size_t i = 0; i < COLUMNS; ++i) {
            __m256i v[TIT_LANE_CHANNELS];
#pragma GCC unroll 3
            for (uint32_t c = 0; c < 3U; ++c) {
                v[c] = _mm256_loadu_si256((const __m256i *)(const void *)(from[c] + (x + i) * TIT_MOST_LANES));
            }
            v[3] = _mm256_set1_epi16(UINT8_MAX);
            undo_colours(is_luma, has_luma, has_green, v);
            join_bytes(v, &low[i], &high[i]);
        }
        turn_square(low);
        turn_square(high);
        for (uint32_t lane = 0; lane < b->count; ++lane) {
            const tit_lane_target *t = &targets[lane];
            if (b->done[lane] && y >= t->part.top && y < t->part.top + t->part.height) {
                put_bytes(t, (uint32_t)x, y, low[lane], high[lane]);
            }
        }
    }
}

/* Whether samples come in the order of the bytes of a pixel, with nothing beside them. */
static bool is_order_plain(const tit_lane_target *t) {
    return t->mixed == NULL && t->planes[0] == 0 && t->planes[1] == 1 && t->planes[2] == 2 &&
           t->planes[3] == TIT_NO_ALPHA;
}

TIT_AVX2 void tit_lanes_store_row(const tit_lane_batch *b, const int16_t *const rows[], uint32_t channels,
                                  const tit_lane_target *targets, uint32_t y) {
    lane_colours colours;
    if (b->lanes == TIT_MOST_LANES && channels == 3U && is_order_plain(&targets[0]) && find_colours(b, &colours)) {
        if (colours.has_luma && colours.has_green) {
            store_squares(b, rows, targets, y, colours.is_luma, true, true);
        } else if (colours.has_luma) {
            store_squares(b, rows, targets, y, colours.is_luma, true, false);
        } else {
            store_squares(b, rows, targets, y, colours.is_luma, false, true);
        }
        return;
    }
    lane_rows sorted;
    for (uint32_t i = 0; i < b->count; i += LANES) {
        for (uint32_t x = 0; x < b->width; x += SPAN) {
            const uint32_t end = (b->width - x < SPAN) ? b->width : x + SPAN;
            sort_row(b, rows, channels, i, x, end, sorted);
            for (uint32_t lane = i; lane < b->count && lane < i + LANES; ++lane) {
                const tit_lane_target *t = &targets[lane];
                if (b->done[lane] && y >= t->part.top && y < t->part.top + t->part.height) {
                    store_lane(t, b->colour_types[lane], channels, lane - i, x, end, y, sorted);
                }
            }
        }
    }
}

void tit_lanes_store(tit_lane_batch *b, uint32_t channels, const tit_lane_target *targets) {
    if (b->tints != NULL) {
        tit_numbers_store(b, targets);
        return;
    }
    if (b->pairs != NULL) {
        tit_pairs_store(b, targets);
        return;
    }
    for (uint32_t y = 0; y < b->height; ++y) {
        const int16_t *rows[TIT_LANE_CHANNELS];
        for (uint32_t c = 0; c < channels; ++c) {
            rows[c] = b->samples + c * b->channel + y * b->row;
        }
        tit_lanes_store_row(b, rows, channels, targets, y);
    }
}

#else

void tit_lanes_store(tit_lane_batch *batch, uint32_t channels, const tit_lane_target *targets) {
    (void)batch;
    (void)channels;
    (void)targets;
}

#endif
