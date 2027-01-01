#include "photo_light.h"

#include <stdatomic.h>

#include "cpu.h"
#include "memory.h"
#include "relay.h"

#if TIT_X86

#include <immintrin.h>

enum {
    STRIP = 16, /* rows done at once; their numbers for all lanes fit the second cache */
    ROWS_ABOVE = 2, /* that they look at */
    AT_ONCE = 32, /* samples */
    NIBBLE = 16, /* what a shuffle looks up */
    UNEVEN = 8, /* threads may wait for the last one during one in so many parts of the time */
    LEAST_MOST_LANES = 11, /* in use, from which on sixteen are quicker than eight */
};

/* A level for a size below 16, and one for the upper four bits of a larger size. Limits above 15 end such a run. */
typedef struct level_table {
    uint8_t small[NIBBLE];
    uint8_t large[NIBBLE];
} level_table;

/* Groups of one size that are written at once, from their last strip up. */
typedef struct light_batch {
    uint32_t first; /* in the list of groups */
    uint32_t count;
    uint32_t lanes;
    uint32_t channel; /* the one behind that which is written, */
    uint32_t end; /* or its rows that are left, if any are */
    uint8_t *streams; /* or null before the first strip */
    size_t room; /* for each of them */
    tit_backward ends[TIT_MOST_STREAM_LANES];
} light_batch;

/* The memory of a thread, which it takes when it needs it. */
typedef struct light_room {
    void *strips;
    uint8_t *streams; /* of a batch that is done, for the next one */
    uint64_t until; /* the work it would have if batches were not handed on */
} light_room;

typedef struct light_writer {
    const tit_light_photo *photo;
    tit_bits *out;
    tit_lane_codes codes;
    level_table misses;
    level_table befores;
    level_table slopes;
    uint32_t *order; /* groups, those of one size side by side */
    light_batch *batches;
    uint32_t batch_count;
    uint32_t lanes; /* at most */
    tit_relay relay; /* of the batches */
    light_room *rooms; /* one for each thread */
    size_t streams; /* bytes for those of any batch, unless they come out very long */
    _Atomic bool failed;
} light_writer;

static uint8_t level_of(uint32_t size, const int16_t *limits, uint32_t count) {
    uint32_t level = 0;
    for (uint32_t i = 0; i < count; ++i) {
        level += (size > (uint32_t)limits[i]) ? 1U : 0U;
    }
    return (uint8_t)level;
}

static void fill_levels(level_table *t, const int16_t *limits, uint32_t count) {
    for (uint32_t i = 0; i < NIBBLE; ++i) {
        t->small[i] = level_of(i, limits, count);
        t->large[i] = level_of(i * NIBBLE, limits, count);
    }
}

/* The numbers of a strip for each lane, then its samples with the rows above them. */
static size_t strip_numbers(uint32_t width) {
    return (size_t)width * STRIP + AT_ONCE;
}

static size_t row_stride(uint32_t width) {
    return width + 2U * (size_t)TIT_PHOTO_PADDING;
}

static size_t room_for(uint32_t width, uint32_t lanes) {
    return strip_numbers(width) * lanes * sizeof(tit_packed) +
           row_stride(width) * (STRIP + ROWS_ABOVE) * TIT_PHOTO_CHANNELS * sizeof(int16_t);
}

TIT_AVX2 static inline __m256i load(const int16_t *from) {
    return _mm256_loadu_si256((const __m256i *)(const void *)from);
}

TIT_AVX2 static inline __m256i table_of(const uint8_t entries[NIBBLE]) {
    return _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)entries));
}

/* The levels of 32 sizes, which come in two vectors and leave with the halves of each apart. */
TIT_AVX2 static inline __m256i levels(__m256i a, __m256i b, const level_table *t) {
    const __m256i nibble = _mm256_set1_epi8(NIBBLE - 1);
    const __m256i sizes = _mm256_packus_epi16(a, b);
    const __m256i low = _mm256_and_si256(sizes, nibble);
    const __m256i high = _mm256_and_si256(_mm256_srli_epi16(sizes, 4), nibble);
    return _mm256_max_epu8(_mm256_shuffle_epi8(table_of(t->small), low), _mm256_shuffle_epi8(table_of(t->large), high));
}

/* The samples around 16 others. */
typedef struct around {
    __m256i left;
    __m256i up;
    __m256i up_left;
} around;

TIT_AVX2 static inline __attribute__((always_inline)) around look_around(const int16_t *at, const int16_t *up,
                                                                         bool has_up) {
    const __m256i left = load(at - 1);
    return (around){.left = left, .up = has_up ? load(up) : left, .up_left = has_up ? load(up - 1) : left};
}

TIT_AVX2 static inline __m256i miss_gradient(__m256i value, const around *a) {
    const __m256i low = _mm256_min_epi16(a->left, a->up);
    const __m256i high = _mm256_max_epi16(a->left, a->up);
    const __m256i sum = _mm256_sub_epi16(_mm256_add_epi16(a->left, a->up), a->up_left);
    return _mm256_sub_epi16(value, _mm256_max_epi16(_mm256_min_epi16(sum, high), low));
}

TIT_AVX2 static inline __m256i larger_size(__m256i a, __m256i b) {
    return _mm256_max_epi16(_mm256_abs_epi16(a), _mm256_abs_epi16(b));
}

/* The largest slope between the samples around, of which there are none with slopes in the first row. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i slope_of(const int16_t *up, const int16_t *above,
                                                                       const around *a, bool has_up) {
    if (!has_up) {
        return _mm256_setzero_si256();
    }
    return _mm256_max_epi16(larger_size(_mm256_sub_epi16(a->left, a->up_left), _mm256_sub_epi16(a->up_left, a->up)),
                            larger_size(_mm256_sub_epi16(a->up, load(up + 1)), _mm256_sub_epi16(a->up, load(above))));
}

/* How far the samples to the left are from the plane through their own neighbours. */
TIT_AVX2 static inline __attribute__((always_inline)) __m256i last_miss(const int16_t *at, const int16_t *up,
                                                                        const around *a, bool has_up) {
    const __m256i step = _mm256_sub_epi16(a->left, load(at - 2));
    return _mm256_abs_epi16(has_up ? _mm256_sub_epi16(step, _mm256_sub_epi16(a->up_left, load(up - 2))) : step);
}

/* Predicts 16 samples as their cells say, and puts the codes of these above the numbers. */
TIT_AVX2 static inline __m256i pack(const int *places, __m256i cells, __m256i value, const around *a) {
    const __m256i even = _mm256_i32gather_epi32(places, _mm256_and_si256(cells, _mm256_set1_epi32(UINT16_MAX)), 4);
    const __m256i odd = _mm256_i32gather_epi32(places, _mm256_srli_epi32(cells, 16), 4);
    const __m256i codes = _mm256_blend_epi16(even, _mm256_slli_epi32(odd, 16), 0xAA);
    const __m256i by_gradient = _mm256_blend_epi16(_mm256_srli_epi32(even, 16), odd, 0xAA);
    const __m256i both = _mm256_add_epi16(a->left, a->up);
    const __m256i mean = _mm256_srai_epi16(_mm256_sub_epi16(both, _mm256_srai_epi16(both, 15)), 1);
    const __m256i left = _mm256_blendv_epi8(_mm256_sub_epi16(value, mean), miss_gradient(value, a), by_gradient);
    const __m256i number = _mm256_xor_si256(_mm256_add_epi16(left, left), _mm256_srai_epi16(left, 15));
    return _mm256_or_si256(number, codes);
}

/* The rows of one channel at hand, and those of the one before it. */
typedef struct light_rows {
    int16_t *at;
    int16_t *up;
    const int16_t *above; /* the row over that one */
    int16_t *before;
    int16_t *before_up;
} light_rows;

/* The samples that stand in for those left of a row, and for the one behind the row above. */
static void put_edge(int16_t *at, int16_t *up, uint32_t width, bool has_up) {
    const int16_t first = has_up ? up[0] : 0;
    at[-1] = first;
    at[-2] = 0;
    up[-1] = first;
    up[-2] = first;
    up[width] = up[width - 1U];
}

/* Packs a row, and up to 31 numbers more. */
TIT_AVX2 static inline __attribute__((always_inline)) void pack_row(const light_writer *w, const int *places,
                                                                    const light_rows *r, uint32_t width, bool has_up,
                                                                    bool has_before, tit_packed *out) {
    enum { HALF = AT_ONCE / 2 };
    const __m256i zero = _mm256_setzero_si256();
    const __m256i steps = _mm256_set1_epi16(TIT_BEFORE_LEVELS * TIT_STEEP_LEVELS | TIT_STEEP_LEVELS << 8);
    for (uint32_t x = 0; x < width; x += AT_ONCE) {
        const int16_t *at[2] = {r->at + x, r->at + x + HALF};
        const int16_t *up[2] = {r->up + x, r->up + x + HALF};
        const around a[2] = {look_around(at[0], up[0], has_up), look_around(at[1], up[1], has_up)};
        const __m256i miss =
            levels(last_miss(at[0], up[0], &a[0], has_up), last_miss(at[1], up[1], &a[1], has_up), &w->misses);
        const __m256i slope = levels(slope_of(up[0], r->above + x, &a[0], has_up),
                                     slope_of(up[1], r->above + x + HALF, &a[1], has_up), &w->slopes);
        __m256i before = zero;
        if (has_before) {
            const int16_t *b[2] = {r->before + x, r->before + x + HALF};
            const around c[2] = {look_around(b[0], r->before_up + x, has_up),
                                 look_around(b[1], r->before_up + x + HALF, has_up)};
            before = levels(_mm256_abs_epi16(miss_gradient(load(b[0]), &c[0])),
                            _mm256_abs_epi16(miss_gradient(load(b[1]), &c[1])), &w->befores);
        }
        const __m256i low = _mm256_add_epi16(_mm256_maddubs_epi16(_mm256_unpacklo_epi8(miss, before), steps),
                                             _mm256_unpacklo_epi8(slope, zero));
        const __m256i high = _mm256_add_epi16(_mm256_maddubs_epi16(_mm256_unpackhi_epi8(miss, before), steps),
                                              _mm256_unpackhi_epi8(slope, zero));
        _mm256_storeu_si256((__m256i *)(void *)(out + x), pack(places, low, load(at[0]), &a[0]));
        _mm256_storeu_si256((__m256i *)(void *)(out + x + HALF), pack(places, high, load(at[1]), &a[1]));
    }
}

/* Packs a strip of one channel of a group. rows holds its samples, those of the rows above first. */
TIT_AVX2 static void pack_strip(const light_writer *w, const tit_photo_group *g, uint32_t channel, uint32_t first,
                                uint32_t end, int16_t *rows, tit_packed *out) {
    const size_t stride = row_stride(g->width);
    const int *places = (const int *)(const void *)(w->photo->places + (size_t)channel * TIT_CHANNEL_CELLS);
    int16_t *of[TIT_PHOTO_CHANNELS];
    for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
        of[c] = rows + c * (STRIP + ROWS_ABOVE) * stride + TIT_PHOTO_PADDING;
    }
    for (uint32_t y = (first > 0U) ? first - ROWS_ABOVE : 0U; y < end; ++y) {
        int16_t *to[TIT_PHOTO_CHANNELS];
        for (uint32_t c = 0; c < TIT_PHOTO_CHANNELS; ++c) {
            to[c] = of[c] + (y + ROWS_ABOVE - first) * stride;
        }
        tit_photo_load_row(g, y, to, false);
    }
    const bool has_before = tit_has_before(channel);
    for (uint32_t y = first; y < end; ++y, out += g->width) {
        const size_t row = (y + ROWS_ABOVE - first) * stride;
        const light_rows r = {
            .at = of[channel] + row,
            .up = of[channel] + row - stride,
            .above = of[channel] + row - ((y > 1U) ? 2U : 1U) * stride,
            .before = of[has_before ? channel - 1U : 0U] + row,
            .before_up = of[has_before ? channel - 1U : 0U] + row - stride,
        };
        put_edge(r.at, r.up, g->width, y > 0U);
        put_edge(r.before, r.before_up, g->width, y > 0U);
        if (y == 0U) {
            pack_row(w, places, &r, g->width, false, has_before, out);
        } else if (has_before) {
            pack_row(w, places, &r, g->width, true, true, out);
        } else {
            pack_row(w, places, &r, g->width, true, false, out);
        }
    }
}

/* What is left of a batch, in rows of a lane. Twice the lanes take little longer. */
static uint64_t cost_of_batch(const light_batch *b, const tit_photo_group *g) {
    const uint32_t channels = (b->streams != NULL) ? b->channel : g->channels;
    return ((uint64_t)channels * g->height + b->end) * g->width * ((b->lanes > TIT_STREAM_LANES) ? 3U : 2U);
}

/* The bytes that a stream hardly ever needs more of. Few need half as much. */
static size_t stream_room(const tit_photo_group *g) {
    return (size_t)g->width * g->height * g->channels + tit_stream_room((size_t)g->width * STRIP);
}

/* Gives each stream so many bytes, and moves what is written of them to the new ends. */
static bool move_streams(light_batch *b, size_t room) {
    uint8_t *streams = tit_new(room * b->lanes);
    for (uint32_t i = 0; streams != NULL && i < b->lanes; ++i) {
        const uint8_t *end = b->streams + (i + 1U) * b->room;
        const size_t bytes = (size_t)(end - b->ends[i].at);
        b->ends[i].at = memcpy(streams + (i + 1U) * room - bytes, b->ends[i].at, bytes);
    }
    if (streams == NULL) {
        return false;
    }
    tit_drop(b->streams);
    b->streams = streams;
    b->room = room;
    return true;
}

static bool start_batch(const light_writer *w, light_room *room, light_batch *b, const tit_photo_group *g) {
    b->streams = (room->streams != NULL) ? room->streams : tit_new(w->streams);
    room->streams = NULL;
    b->room = stream_room(g);
    b->channel = g->channels;
    for (uint32_t i = 0; b->streams != NULL && i < b->lanes; ++i) {
        b->ends[i] = (tit_backward){.at = b->streams + (i + 1U) * b->room, .state = TIT_ANS_INITIAL};
    }
    return b->streams != NULL;
}

/* Sees to it that each stream has room for one more strip. */
static bool make_room(light_batch *b, const tit_photo_group *g) {
    size_t least = SIZE_MAX;
    for (uint32_t i = 0; i < b->lanes; ++i) {
        const size_t left = (size_t)(b->ends[i].at - b->streams) - i * b->room;
        least = (left < least) ? left : least;
    }
    const size_t numbers = (size_t)g->width * g->height * g->channels;
    return least >= tit_stream_room((size_t)g->width * STRIP) || move_streams(b, tit_stream_room(numbers) + b->room);
}

/* Hands over what has been written, which is complete. */
static bool finish_batch(const light_writer *w, light_room *room, light_batch *b, const tit_photo_group *g) {
    bool ok = true;
    for (uint32_t i = 0; i < b->count; ++i) {
        const uint8_t *end = b->streams + (i + 1U) * b->room;
        ok = tit_backward_append(&w->out[w->order[b->first + i]], &b->ends[i], end) && ok;
    }
    if (room->streams != NULL || b->room != stream_room(g)) {
        tit_drop(b->streams); /* of another size, or one too many */
    } else {
        room->streams = b->streams;
    }
    b->streams = NULL;
    return ok;
}

/* Writes the next strip, which is the one above the last, and tells how many are left. False without memory. */
static bool write_strip(const light_writer *w, light_room *room, light_batch *b, uint64_t *left) {
    const uint32_t *order = w->order + b->first;
    tit_photo_group groups[TIT_MOST_STREAM_LANES];
    for (uint32_t i = 0; i < b->count; ++i) {
        groups[i] = tit_photo_group_at(w->photo->pixels, w->photo->channels, w->photo->group_dim, order[i]);
        groups[i].transform = w->photo->transforms[order[i]];
    }
    if ((b->streams == NULL && !start_batch(w, room, b, &groups[0])) || !make_room(b, &groups[0])) {
        return false;
    }
    if (b->end == 0U) {
        b->channel -= 1U;
        b->end = groups[0].height;
    }
    const size_t each = strip_numbers(groups[0].width);
    const uint32_t first = (b->end - 1U) / STRIP * STRIP;
    tit_packed *numbers = room->strips;
    int16_t *rows = (int16_t *)room->strips + each * b->lanes;
    const tit_packed *from[TIT_MOST_STREAM_LANES];
    for (uint32_t i = 0; i < b->lanes; ++i) {
        from[i] = numbers + ((i < b->count) ? i : 0U) * each; /* spare lanes repeat the first */
    }
    for (uint32_t i = 0; i < b->count; ++i) {
        pack_strip(w, &groups[i], b->channel, first, b->end, rows, numbers + i * each);
    }
    tit_lanes_put(&w->codes, w->photo->codes, from, b->lanes > TIT_STREAM_LANES,
                  (size_t)groups[0].width * (b->end - first), b->ends);
    b->end = first;
    *left = cost_of_batch(b, &groups[0]);
    return *left > 0U || finish_batch(w, room, b, &groups[0]);
}

static void write_batches(void *context, uint32_t worker, uint32_t index) {
    light_writer *w = context;
    (void)index;
    light_room *room = &w->rooms[worker];
    if (room->strips == NULL) {
        const tit_photo_group g = tit_photo_group_at(w->photo->pixels, w->photo->channels, w->photo->group_dim, 0U);
        room->strips = tit_new(room_for(g.width, w->lanes));
    }
    uint32_t taken[TIT_RELAY_PAIR];
    for (uint32_t had = 0; tit_relay_take(&w->relay, UINT32_MAX, taken, had) > 0U; had = 1U) {
        if (room->strips == NULL || !write_strip(w, room, &w->batches[taken[0]], &w->relay.pieces[taken[0]].left)) {
            atomic_store(&w->failed, true);
            tit_relay_end(&w->relay);
        }
        tit_relay_give(&w->relay, taken, 1U);
    }
}

/*
 * Puts groups of one size side by side: whole ones, then those at the right edge, at the lower one and in the corner.
 */
static void make_batches(light_writer *w, uint32_t groups) {
    enum { SIZES = 4 };
    const tit_light_photo *p = w->photo;
    const tit_photo_group whole = tit_photo_group_at(p->pixels, p->channels, p->group_dim, 0U);
    w->streams = stream_room(&whole) * w->lanes;
    uint32_t count = 0;
    for (uint32_t size = 0; size < SIZES; ++size) {
        const uint32_t start = count;
        for (uint32_t i = 0; i < groups; ++i) {
            const tit_photo_group g = tit_photo_group_at(p->pixels, p->channels, p->group_dim, i);
            if (((g.width < whole.width) ? 1U : 0U) + ((g.height < whole.height) ? 2U : 0U) == size) {
                w->order[count++] = i;
            }
        }
        for (uint32_t first = start; first < count;) {
            const uint32_t left = count - first;
            const uint32_t lanes = (left < LEAST_MOST_LANES) ? TIT_STREAM_LANES : w->lanes;
            const light_batch batch = {.first = first, .count = (left < lanes) ? left : lanes, .lanes = lanes};
            const tit_photo_group g = tit_photo_group_at(p->pixels, p->channels, p->group_dim, w->order[first]);
            w->relay.pieces[w->batch_count].left = cost_of_batch(&batch, &g);
            w->batches[w->batch_count++] = batch;
            first += batch.count;
        }
    }
}

/*
 * Whether all threads would end at about the same time if each wrote one batch after the other. Where there are few
 * batches, some of the threads may still be busy with something else.
 */
static bool is_balanced(const light_writer *w, uint32_t threads) {
    if (w->batch_count < 2U * threads) {
        return false;
    }
    uint64_t sum = 0;
    uint64_t last = 0;
    for (uint32_t i = 0; i < w->batch_count; ++i) {
        light_room *first = &w->rooms[0];
        for (uint32_t k = 1; k < threads; ++k) {
            first = (w->rooms[k].until < first->until) ? &w->rooms[k] : first;
        }
        first->until += w->relay.pieces[i].left;
        last = (first->until > last) ? first->until : last;
        sum += w->relay.pieces[i].left;
    }
    return last * threads <= sum + sum / UNEVEN;
}

bool tit_light_write(const tit_light_photo *photo, tit_pool *pool, tit_bits *out) {
    const uint32_t groups = ((photo->pixels->width + photo->group_dim - 1U) / photo->group_dim) *
                            ((photo->pixels->height + photo->group_dim - 1U) / photo->group_dim);
    const uint32_t threads = tit_pool_threads(pool);
    light_writer *w = tit_new_zeroed(1, sizeof *w);
    if (w == NULL) {
        return false;
    }
    w->photo = photo;
    w->out = out;
    w->lanes = (groups / threads < TIT_MOST_STREAM_LANES) ? TIT_STREAM_LANES : TIT_MOST_STREAM_LANES;
    w->order = tit_new(groups * sizeof *w->order);
    w->batches = tit_new(groups * sizeof *w->batches);
    w->relay.pieces = tit_new_zeroed(groups, sizeof *w->relay.pieces);
    w->rooms = tit_new_zeroed(threads, sizeof *w->rooms);
    bool ok = w->order != NULL && w->batches != NULL && w->relay.pieces != NULL && w->rooms != NULL;
    if (ok) {
        tit_lanes_prepare(&w->codes, photo->codes, photo->code_count);
        fill_levels(&w->misses, tit_miss_limits, TIT_MISS_LEVELS - 1U);
        fill_levels(&w->befores, tit_before_limits, TIT_BEFORE_LEVELS - 1U);
        fill_levels(&w->slopes, tit_steep_limits, TIT_STEEP_LEVELS - 1U);
        make_batches(w, groups);
        w->relay.count = w->batch_count;
        w->relay.threads = threads;
        w->relay.keeps = is_balanced(w, threads);
        tit_relay_open(&w->relay);
        tit_pool_run(pool, (w->batch_count < threads) ? w->batch_count : threads, write_batches, w);
        tit_relay_close(&w->relay);
        ok = !atomic_load(&w->failed);
    }
    for (uint32_t i = 0; w->rooms != NULL && i < threads; ++i) {
        tit_drop(w->rooms[i].strips);
        tit_drop(w->rooms[i].streams);
    }
    for (uint32_t i = 0; i < w->batch_count; ++i) {
        tit_drop(w->batches[i].streams); /* of those that failed */
    }
    tit_drop(w->rooms);
    tit_drop(w->batches);
    tit_drop(w->relay.pieces);
    tit_drop(w->order);
    tit_drop(w);
    return ok;
}

bool tit_light_suits(uint32_t groups, uint32_t threads) {
    return tit_cpu_has_avx2() && groups / threads >= TIT_STREAM_LANES / 2U;
}

#else

bool tit_light_write(const tit_light_photo *photo, tit_pool *pool, tit_bits *out) {
    (void)photo;
    (void)pool;
    (void)out;
    return false;
}

bool tit_light_suits(uint32_t groups, uint32_t threads) {
    (void)groups;
    (void)threads;
    return false;
}

#endif
