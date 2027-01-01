#define _POSIX_C_SOURCE 200809L

#include "titellus-convert.h"

#include <stdlib.h>
#include <string.h>

#include <pthread.h>
#include <unistd.h>

#include "deflate.h"

enum {
    PIECE_BYTES = 256 * 1024, /* filtered bytes one thread codes at a time */
    MAX_THREADS = 8,
    THREAD_BYTES = 1024 * 1024, /* a thread is started for each of these */
    HUGE_PAGE_BYTES = 2 * 1024 * 1024,
    MAX_WIDTH = 1000000, /* what libpng reads unless told otherwise */
    CHUNK_HEAD_BYTES = 8,
    ZLIB_HEAD_BYTES = 2,
    ADLER_BYTES = 4,
    CRC_BYTES = 4,
    SOFT_STEP = 12,
    SAMPLE_STEP = 32,
};

typedef enum png_filter {
    FILTER_NONE = 0,
    FILTER_SUB,
    FILTER_UP,
    FILTER_AVERAGE,
    FILTER_PAETH,
} png_filter;

enum {
    FILTER_COUNT = FILTER_PAETH + 1,
};

typedef struct crc_table {
    uint32_t t[8][256];
} crc_table;

typedef struct png_shared {
    const titellus_rows *rows;
    titellus_options options;
    const titellus_sink *sink;
    uint32_t loaded_bytes; /* of a pixel as it is read, 3 or 4 */
    bool is_swapped; /* blue comes first */
    uint32_t channels;
    size_t row_bytes;
    uint32_t piece_rows;
    uint32_t pieces;
    crc_table crc;
    pthread_mutex_t read_lock; /* guards next_piece, last_row and the source */
    uint32_t next_piece;
    uint8_t *last_row; /* the unfiltered row above the next piece */
    pthread_mutex_t write_lock; /* guards the rest and the sink */
    pthread_cond_t written;
    uint32_t next_written;
    uint32_t adler;
    titellus_status status;
} png_shared;

typedef struct png_worker {
    png_shared *shared;
    tit_deflate *deflate;
    uint8_t *above; /* the unfiltered row above the piece */
    uint8_t *scratch;
    uint8_t *lines; /* filtered rows, each after its filter byte */
    uint8_t *pixels; /* as read: inside lines, far enough in that packing never overtakes reading */
    uint8_t *out;
} png_worker;

static void store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24U);
    p[1] = (uint8_t)(v >> 16U);
    p[2] = (uint8_t)(v >> 8U);
    p[3] = (uint8_t)v;
}

static void init_crc(crc_table *table) {
    for (uint32_t n = 0; n < 256U; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k) {
            c = (c >> 1U) ^ ((c & 1U) != 0U ? UINT32_C(0xEDB88320) : 0U);
        }
        table->t[0][n] = c;
    }
    for (uint32_t n = 0; n < 256U; ++n) {
        for (size_t k = 1; k < 8U; ++k) {
            uint32_t c = table->t[k - 1U][n];
            table->t[k][n] = (c >> 8U) ^ table->t[0][c & 0xFFU];
        }
    }
}

static uint32_t update_crc(const crc_table *table, uint32_t crc, const uint8_t *p, size_t len) {
    for (; len >= 8U; len -= 8U, p += 8) {
        crc ^= (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U | (uint32_t)p[3] << 24U;
        crc = table->t[7][crc & 0xFFU] ^ table->t[6][(crc >> 8U) & 0xFFU] ^ table->t[5][(crc >> 16U) & 0xFFU] ^
              table->t[4][crc >> 24U] ^ table->t[3][p[4]] ^ table->t[2][p[5]] ^ table->t[1][p[6]] ^ table->t[0][p[7]];
    }
    for (; len > 0U; --len) {
        crc = (crc >> 8U) ^ table->t[0][(crc ^ *p++) & 0xFFU];
    }
    return crc;
}

/* Drops the fourth byte. out may be the pixels themselves or lie below them. */
static void pack_rgb(const uint8_t *from, uint8_t *out, size_t pixels) {
    /* The two spare bytes of every eight-byte store are overwritten by the next one. */
    for (; pixels > 2U; pixels -= 2U, from += 8, out += 6) {
        uint64_t v;
        memcpy(&v, from, sizeof v);
        v = (v & UINT64_C(0xFFFFFF)) | ((v >> 8U) & UINT64_C(0xFFFFFF000000));
        memcpy(out, &v, sizeof v);
    }
    for (; pixels > 0U; --pixels, from += 4, out += 3) {
        memmove(out, from, 3U);
    }
}

/*
 * Screens repeat exact pixels, which matching finds best in unfiltered rows. In photographs and gradients most
 * bytes that differ from both neighbours differ by little, and there a filter leaves small numbers to code.
 */
static bool row_is_soft(const uint8_t *restrict row, const uint8_t *restrict above, size_t len, size_t channels) {
    size_t changed = 0;
    size_t soft = 0;
    for (size_t i = channels; i < len;) {
        size_t end = (len - i < 240U) ? len : i + 240U;
        uint8_t part_changed = 0;
        uint8_t part_soft = 0;
        for (; i < end; ++i) {
            uint8_t left = row[i - channels];
            uint8_t differs = (row[i] != left) & (row[i] != above[i]);
            uint8_t step = (uint8_t)(row[i] - left + SOFT_STEP);
            part_changed = (uint8_t)(part_changed + differs);
            part_soft = (uint8_t)(part_soft + (differs & (step <= 2 * SOFT_STEP)));
        }
        changed += part_changed;
        soft += part_soft;
    }
    return soft * 2U > changed && soft * 256U > len;
}

typedef uint8_t bytes8 __attribute__((vector_size(8)));
typedef int16_t wide8 __attribute__((vector_size(16)));

static wide8 load_wide(const uint8_t *p) {
    bytes8 v;
    memcpy(&v, p, sizeof v);
    return __builtin_convertvector(v, wide8);
}

static wide8 magnitude(wide8 v) {
    wide8 sign = v >> 15;
    return (v ^ sign) - sign;
}

static inline wide8 predict(png_filter filter, wide8 left, wide8 up, wide8 corner) {
    switch (filter) {
    case FILTER_NONE:
        break;
    case FILTER_SUB:
        return left;
    case FILTER_UP:
        return up;
    case FILTER_AVERAGE:
        return (left + up) >> 1;
    case FILTER_PAETH: {
        wide8 to_left = magnitude(up - corner);
        wide8 to_up = magnitude(left - corner);
        wide8 to_corner = magnitude(left + up - 2 * corner);
        wide8 use_left = (to_left <= to_up) & (to_left <= to_corner);
        wide8 use_up = to_up <= to_corner;
        return (left & use_left) | (~use_left & ((up & use_up) | (corner & ~use_up)));
    }
    }
    return (wide8){0};
}

/* The filter that leaves the smallest numbers in a quarter of the row, eight bytes out of every 32. */
static png_filter pick_filter(const uint8_t *row, const uint8_t *above, size_t len, size_t channels) {
    uint64_t cost[FILTER_COUNT] = {0};
    for (size_t i = channels; i + 8U <= len;) {
        wide8 sum[FILTER_COUNT] = {{0}};
        for (int block = 0; block < 128 && i + 8U <= len; ++block, i += SAMPLE_STEP) {
            wide8 here = load_wide(row + i);
            wide8 left = load_wide(row + i - channels);
            wide8 up = load_wide(above + i);
            wide8 corner = load_wide(above + i - channels);
            for (int f = FILTER_SUB; f < FILTER_COUNT; ++f) {
                sum[f] += magnitude(here - predict((png_filter)f, left, up, corner));
            }
        }
        for (int f = FILTER_SUB; f < FILTER_COUNT; ++f) {
            for (int lane = 0; lane < 8; ++lane) {
                cost[f] += (uint64_t)sum[f][lane];
            }
        }
    }
    png_filter best = FILTER_PAETH;
    for (int f = FILTER_SUB; f < FILTER_PAETH; ++f) {
        best = (cost[f] < cost[best]) ? (png_filter)f : best;
    }
    return best;
}

static inline void filter_with(png_filter filter, const uint8_t *row, const uint8_t *above, uint8_t *out, size_t len,
                               size_t channels) {
    for (size_t i = channels; i < len; i += 8U) {
        uint8_t part[4][8] = {{0}};
        const uint8_t *in[4] = {row + i, row + i - channels, above + i, above + i - channels};
        size_t n = len - i;
        if (n < 8U) {
            for (int k = 0; k < 4; ++k) {
                memcpy(part[k], in[k], n);
                in[k] = part[k];
            }
        }
        wide8 v = load_wide(in[0]) - predict(filter, load_wide(in[1]), load_wide(in[2]), load_wide(in[3]));
        bytes8 coded = __builtin_convertvector(v, bytes8);
        memcpy(out + i, &coded, (n < 8U) ? n : 8U);
    }
}

static void filter_row(png_filter filter, const uint8_t *row, const uint8_t *above, uint8_t *out, size_t len,
                       size_t channels) {
    /* The first pixel has nothing to its left. */
    for (size_t i = 0; i < channels; ++i) {
        uint8_t up = (filter == FILTER_SUB) ? 0U : (filter == FILTER_AVERAGE) ? above[i] >> 1U : above[i];
        out[i] = (uint8_t)(row[i] - up);
    }
    switch (filter) {
    case FILTER_NONE:
        break;
    case FILTER_SUB:
        filter_with(FILTER_SUB, row, above, out, len, channels);
        break;
    case FILTER_UP:
        filter_with(FILTER_UP, row, above, out, len, channels);
        break;
    case FILTER_AVERAGE:
        filter_with(FILTER_AVERAGE, row, above, out, len, channels);
        break;
    case FILTER_PAETH:
        filter_with(FILTER_PAETH, row, above, out, len, channels);
        break;
    }
}

/* Red first and as many channels as the file has. out may be the pixels themselves or lie below them. */
static void pack_row(const png_shared *s, const uint8_t *pixels, uint8_t *out) {
    const size_t width = s->rows->width;
    if (s->loaded_bytes == s->channels) {
        memmove(out, pixels, s->row_bytes);
    } else {
        pack_rgb(pixels, out, width);
    }
    if (s->is_swapped) {
        for (size_t x = 0; x < s->row_bytes; x += s->channels) {
            const uint8_t blue = out[x];
            out[x] = out[x + 2U];
            out[x + 2U] = blue;
        }
    }
}

static png_filter choose_filter(const png_shared *s, const uint8_t *row, const uint8_t *above, png_filter previous) {
    if (row_is_soft(row, above, s->row_bytes, s->channels)) {
        return pick_filter(row, above, s->row_bytes, s->channels);
    }
    /* A repeated row matches the one above only while that is unfiltered. Otherwise it becomes zeros. */
    if (previous != FILTER_NONE && memcmp(row, above, s->row_bytes) == 0) {
        return FILTER_UP;
    }
    return FILTER_NONE;
}

/* Turns the pixels that were read into filtered rows in the same memory. */
static void filter_piece(const png_shared *s, const png_worker *w, uint32_t rows) {
    size_t line = s->row_bytes + 1U;
    size_t stride = (size_t)s->rows->width * s->loaded_bytes;
    png_filter filter = FILTER_NONE;
    for (uint32_t y = 0; y < rows; ++y) {
        uint8_t *row = w->lines + y * line + 1U;
        pack_row(s, w->pixels + y * stride, row);
        filter = choose_filter(s, row, (y == 0U) ? w->above : row - line, filter);
        row[-1] = (uint8_t)filter;
    }
    /* From the bottom up, so that the row above still holds its pixels. */
    for (uint32_t y = rows; y-- > 0U;) {
        uint8_t *row = w->lines + y * line + 1U;
        if (row[-1] != FILTER_NONE) {
            memcpy(w->scratch, row, s->row_bytes);
            filter_row((png_filter)row[-1], w->scratch, (y == 0U) ? w->above : row - line, row, s->row_bytes,
                       s->channels);
        }
    }
}

static size_t align_part(size_t bytes) {
    return (bytes + 63U) & ~(size_t)63U;
}

/* Divides memory among a worker's buffers, or only measures it when memory is NULL. */
static size_t place_worker(png_worker *w, png_shared *s, uint8_t *memory) {
    size_t filtered = (size_t)s->piece_rows * (s->row_bytes + 1U);
    const size_t sizes[] = {
        tit_deflate_size(),
        s->row_bytes,
        s->row_bytes,
        (size_t)s->piece_rows * ((size_t)s->rows->width * s->loaded_bytes + 1U),
        CHUNK_HEAD_BYTES + ZLIB_HEAD_BYTES + tit_deflate_bound(filtered) + ADLER_BYTES + CRC_BYTES,
    };
    enum { PARTS = sizeof sizes / sizeof *sizes };
    size_t offset[PARTS + 1] = {0};
    for (size_t i = 0; i < PARTS; ++i) {
        offset[i + 1U] = offset[i] + align_part(sizes[i]);
    }
    if (memory != NULL) {
        *w = (png_worker){
            .shared = s,
            .deflate = tit_deflate_init(memory),
            .above = memory + offset[1],
            .scratch = memory + offset[2],
            .lines = memory + offset[3],
            .pixels = memory + offset[3] + s->piece_rows,
            .out = memory + offset[4],
        };
    }
    return offset[PARTS];
}

/*
 * One aligned block for all threads: where the system hands out huge pages it costs four page faults, not a thousand.
 */
static uint8_t *alloc_workers(size_t bytes) {
    if (bytes < HUGE_PAGE_BYTES) {
        return malloc(bytes);
    }
    return aligned_alloc(HUGE_PAGE_BYTES, (bytes + HUGE_PAGE_BYTES - 1U) & ~(size_t)(HUGE_PAGE_BYTES - 1U));
}

static void stop(png_shared *s, titellus_status status) {
    pthread_mutex_lock(&s->write_lock);
    if (s->status == TITELLUS_OK) {
        s->status = status;
    }
    pthread_cond_broadcast(&s->written);
    pthread_mutex_unlock(&s->write_lock);
}

static bool stopped(png_shared *s) {
    pthread_mutex_lock(&s->write_lock);
    bool result = s->status != TITELLUS_OK;
    pthread_mutex_unlock(&s->write_lock);
    return result;
}

/* Takes the next piece in picture order; false when none is left or the picture failed. */
static bool read_piece(png_shared *s, const png_worker *w, uint32_t *piece, uint32_t *rows) {
    const titellus_rows *from = s->rows;
    const size_t stride = (size_t)from->width * s->loaded_bytes;
    pthread_mutex_lock(&s->read_lock);
    bool more = s->next_piece < s->pieces && !stopped(s);
    if (more) {
        *piece = s->next_piece++;
        const uint32_t start = *piece * s->piece_rows;
        *rows = (from->height - start < s->piece_rows) ? from->height - start : s->piece_rows;
        if (s->options.cancelled != NULL && s->options.cancelled(s->options.cancel_context)) {
            stop(s, TITELLUS_CANCELLED);
            more = false;
        } else if (!from->read(from->context, start, *rows, w->pixels, stride)) {
            stop(s, TITELLUS_SOURCE_FAILED);
            more = false;
        } else {
            memcpy(w->above, s->last_row, s->row_bytes);
            pack_row(s, w->pixels + (size_t)(*rows - 1U) * stride, s->last_row);
        }
    }
    pthread_mutex_unlock(&s->read_lock);
    return more;
}

static void write_piece(png_shared *s, const png_worker *w, uint32_t piece, size_t raw, size_t coded) {
    bool last = piece + 1U == s->pieces;
    uint8_t *data = w->out + CHUNK_HEAD_BYTES;
    size_t len = coded + ((piece == 0U) ? ZLIB_HEAD_BYTES : 0U);
    store_be32(w->out, (uint32_t)(len + (last ? ADLER_BYTES : 0U)));
    memcpy(w->out + 4, "IDAT", 4U);
    uint32_t adler = tit_adler32(1U, w->lines, raw);
    uint32_t crc = update_crc(&s->crc, UINT32_MAX, w->out + 4, 4U + len);

    pthread_mutex_lock(&s->write_lock);
    while (s->next_written != piece && s->status == TITELLUS_OK) {
        pthread_cond_wait(&s->written, &s->write_lock);
    }
    if (s->status == TITELLUS_OK) {
        s->adler = tit_adler32_join(s->adler, adler, raw);
        if (last) {
            store_be32(data + len, s->adler);
            crc = update_crc(&s->crc, crc, data + len, ADLER_BYTES);
            len += ADLER_BYTES;
        }
        store_be32(data + len, ~crc);
        size_t total = CHUNK_HEAD_BYTES + len + CRC_BYTES;
        if (!s->sink->write(s->sink->context, w->out, total)) {
            s->status = TITELLUS_SINK_FAILED;
        }
        s->next_written += 1U;
        pthread_cond_broadcast(&s->written);
    }
    pthread_mutex_unlock(&s->write_lock);
}

static void *run_worker(void *arg) {
    png_worker *w = arg;
    png_shared *s = w->shared;
    uint32_t piece = 0;
    uint32_t rows = 0;
    while (read_piece(s, w, &piece, &rows)) {
        filter_piece(s, w, rows);
        size_t raw = (size_t)rows * (s->row_bytes + 1U);
        uint8_t *data = w->out + CHUNK_HEAD_BYTES;
        if (piece == 0U) {
            *data++ = 0x78U; /* zlib: deflate with a 32 KiB window, fastest level */
            *data++ = 0x01U;
        }
        bool last = piece + 1U == s->pieces;
        size_t coded = tit_deflate_encode(w->deflate, w->lines, raw, s->channels, s->row_bytes + 1U, last, data);
        write_piece(s, w, piece, raw, coded);
    }
    return NULL;
}

static bool write_header(const png_shared *s) {
    static const uint8_t signature[8] = {0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n'};
    uint8_t head[33] = {[11] = 13U, [12] = 'I', 'H', 'D', 'R', [24] = 8U, [25] = (s->channels == 4U) ? 6U : 2U};
    memcpy(head, signature, sizeof signature);
    store_be32(head + 16, s->rows->width);
    store_be32(head + 20, s->rows->height);
    store_be32(head + 29, ~update_crc(&s->crc, UINT32_MAX, head + 12, 17U));
    return s->sink->write(s->sink->context, head, sizeof head);
}

static uint32_t thread_count(uint64_t bytes, uint32_t pieces, uint32_t asked) {
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    uint64_t threads = (asked != 0U) ? asked : (cores >= 4L) ? (uint64_t)cores / 2U : 1U;
    const uint64_t limits[] = {MAX_THREADS, bytes / THREAD_BYTES + 1U, pieces};
    for (size_t i = 0; i < sizeof limits / sizeof *limits; ++i) {
        threads = (threads < limits[i]) ? threads : limits[i];
    }
    return (uint32_t)threads;
}

/* The calling thread codes too, and alone if no other can be started. */
static void run_workers(png_shared *s, uint8_t *memory, size_t worker_bytes, uint32_t count) {
    png_worker workers[MAX_THREADS];
    pthread_t threads[MAX_THREADS];
    for (uint32_t i = 0; i < count; ++i) {
        (void)place_worker(&workers[i], s, memory + i * worker_bytes);
    }
    uint32_t started = 1;
    while (started < count && pthread_create(&threads[started], NULL, run_worker, &workers[started]) == 0) {
        started += 1U;
    }
    (void)run_worker(&workers[0]);
    for (uint32_t i = 1; i < started; ++i) {
        pthread_join(threads[i], NULL);
    }
}

titellus_status titellus_write_png(const titellus_rows *rows, const titellus_options *options,
                                   const titellus_sink *sink) {
    if (rows->width == 0U || rows->height == 0U || rows->layout > TITELLUS_BGR) {
        return TITELLUS_BAD_ARGUMENT;
    }
    if (rows->colour != NULL || rows->is_multiplied) {
        return TITELLUS_UNSUPPORTED;
    }
    if (rows->width > MAX_WIDTH || rows->height > INT32_MAX) {
        return TITELLUS_TOO_LARGE;
    }
    const bool has_alpha = rows->layout == TITELLUS_RGBA || rows->layout == TITELLUS_BGRA;
    const uint32_t channels = has_alpha ? 4U : 3U;
    const size_t row_bytes = (size_t)rows->width * channels;
    size_t piece_rows = PIECE_BYTES / (row_bytes + 1U);
    piece_rows = (piece_rows == 0U) ? 1U : (piece_rows > rows->height) ? rows->height : piece_rows;
    png_shared s = {
        .rows = rows,
        .options = (options != NULL) ? *options : (titellus_options){0},
        .sink = sink,
        .loaded_bytes = (rows->layout == TITELLUS_RGB || rows->layout == TITELLUS_BGR) ? 3U : 4U,
        .is_swapped = rows->layout == TITELLUS_BGRA || rows->layout == TITELLUS_BGRX || rows->layout == TITELLUS_BGR,
        .channels = channels,
        .row_bytes = row_bytes,
        .piece_rows = (uint32_t)piece_rows,
        .pieces = (uint32_t)((rows->height + piece_rows - 1U) / piece_rows),
        .read_lock = PTHREAD_MUTEX_INITIALIZER,
        .last_row = calloc(1U, row_bytes),
        .write_lock = PTHREAD_MUTEX_INITIALIZER,
        .written = PTHREAD_COND_INITIALIZER,
        .adler = 1U,
        .status = TITELLUS_OK,
    };
    const uint32_t threads = thread_count((uint64_t)rows->height * (row_bytes + 1U), s.pieces, s.options.threads);
    const size_t worker_bytes = place_worker(NULL, &s, NULL);
    uint8_t *memory = alloc_workers(threads * worker_bytes);
    if (memory == NULL || s.last_row == NULL) {
        s.status = TITELLUS_NO_MEMORY;
        goto done;
    }
    init_crc(&s.crc);
    if (!write_header(&s)) {
        s.status = TITELLUS_SINK_FAILED;
        goto done;
    }
    run_workers(&s, memory, worker_bytes, threads);
    static const uint8_t end[12] = {0U, 0U, 0U, 0U, 'I', 'E', 'N', 'D', 0xAEU, 0x42U, 0x60U, 0x82U};
    if (s.status == TITELLUS_OK && !sink->write(sink->context, end, sizeof end)) {
        s.status = TITELLUS_SINK_FAILED;
    }
done:
    free(memory);
    pthread_cond_destroy(&s.written);
    pthread_mutex_destroy(&s.write_lock);
    pthread_mutex_destroy(&s.read_lock);
    free(s.last_row);
    return s.status;
}
