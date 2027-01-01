#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "entropy.h"
#include "memory.h"
#include "record_frame.h"
#include "titellus-recording.h"

/*
 * Recordings are drawn from numbers: typing, scrolling, moving boxes, new pages. What is played has to be what was
 * recorded, from every place, and any other file has to give an error.
 */
enum {
    MOST_FRAMES = 64,
    KINDS = 12,
    LAYOUTS = 4,
};

typedef struct bytes {
    uint8_t *data;
    size_t size;
    size_t capacity;
    size_t most; /* that are taken before the sink fails, or 0 */
} bytes;

static bool take(void *context, const uint8_t *data, size_t size) {
    bytes *b = context;
    if (b->most != 0U && b->size + size > b->most) {
        return false;
    }
    if (b->size + size > b->capacity) {
        b->capacity = (b->size + size) * 2U;
        b->data = realloc(b->data, b->capacity);
        CHECK(b->data != NULL);
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
    return true;
}

typedef struct movie {
    uint32_t width;
    uint32_t height;
    uint32_t count;
    uint32_t *frames[MOST_FRAMES]; /* red lowest, the fourth byte 255 */
    uint32_t ticks[MOST_FRAMES];
} movie;

static uint32_t random_state;

static uint32_t next(void) {
    random_state ^= random_state << 13U;
    random_state ^= random_state >> 17U;
    random_state ^= random_state << 5U;
    return random_state;
}

static uint32_t below(uint32_t limit) {
    return (uint32_t)((uint64_t)next() * limit >> 32U);
}

static void fill_box(const movie *m, uint32_t *p, titellus_rectangle r, uint32_t colour) {
    for (uint32_t y = r.top; y < r.top + r.height && y < m->height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width && x < m->width; ++x) {
            p[(size_t)y * m->width + x] = colour | 0xFF000000U;
        }
    }
}

/* A letter is a few strokes that its number tells. */
static void draw_letter(const movie *m, uint32_t *p, uint32_t x, uint32_t y, uint32_t letter, uint32_t colour) {
    for (uint32_t i = 0; i < 4U; ++i) {
        const uint32_t bits = letter * 2654435761U >> (i * 7U);
        const titellus_rectangle stroke = {x + (bits & 3U), y + (bits >> 2U & 7U), (bits >> 5U & 1U) != 0U ? 5U : 1U,
                                           (bits >> 5U & 1U) != 0U ? 1U : 6U};
        fill_box(m, p, stroke, colour);
    }
}

static void draw_text(const movie *m, uint32_t *p, titellus_rectangle r) {
    for (uint32_t y = r.top; y + 14U <= r.top + r.height; y += 16U) {
        const uint32_t colour = (below(3U) == 0U) ? 0x2040C0U : 0x101010U;
        for (uint32_t x = r.left; x + 8U <= r.left + r.width; x += 8U) {
            if (below(6U) != 0U) {
                draw_letter(m, p, x, y, 1U + below(26U), colour);
            }
        }
    }
}

static void draw_noise(const movie *m, uint32_t *p, titellus_rectangle r) {
    for (uint32_t y = r.top; y < r.top + r.height && y < m->height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width && x < m->width; ++x) {
            const uint32_t grey = (x * 3U + y * 2U + (next() & 7U)) & 255U;
            p[(size_t)y * m->width + x] = 0xFF000000U | grey << 16U | (grey / 2U + 60U) << 8U | (255U - grey);
        }
    }
}

static titellus_rectangle any_box(uint32_t width, uint32_t height) {
    titellus_rectangle r = {.left = below(width), .top = below(height)};
    r.width = 1U + below(width - r.left);
    r.height = 1U + below(height - r.top);
    return r;
}

/* Moves what is in a box, all of which stays inside. */
static void move_box(const movie *m, uint32_t *p, const uint32_t *before, titellus_rectangle r, int32_t dx,
                     int32_t dy) {
    for (uint32_t y = r.top; y < r.top + r.height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width; ++x) {
            const int64_t fx = (int64_t)x - dx;
            const int64_t fy = (int64_t)y - dy;
            if (fx >= r.left && fy >= r.top && fx < r.left + r.width && fy < r.top + r.height) {
                p[(size_t)y * m->width + x] = before[(size_t)fy * m->width + (size_t)fx];
            }
        }
    }
}

/* Mixes a colour into all pixels of a box. */
static void fade(const movie *m, uint32_t *p, titellus_rectangle r) {
    const uint32_t colour = next();
    const uint32_t share = 1U + below(60U);
    for (uint32_t y = r.top; y < r.top + r.height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width; ++x) {
            uint32_t *pixel = &p[(size_t)y * m->width + x];
            uint32_t mixed = 0xFF000000U;
            for (uint32_t c = 0; c < 24U; c += 8U) {
                mixed |= ((*pixel >> c & 255U) * (256U - share) + (colour >> c & 255U) * share) / 256U << c;
            }
            *pixel = mixed;
        }
    }
}

/* What a film does: all pixels of a box change by some levels at most, but for a few that turn from black to white. */
static void change_a_little(const movie *m, uint32_t *p, titellus_rectangle r, uint32_t levels) {
    for (uint32_t y = r.top; y < r.top + r.height; ++y) {
        for (uint32_t x = r.left; x < r.left + r.width; ++x) {
            uint32_t *pixel = &p[(size_t)y * m->width + x];
            const uint32_t change = next();
            uint32_t changed = 0xFF000000U;
            for (uint32_t c = 0; c < 24U; c += 8U) {
                const uint32_t value = (*pixel >> c & 255U) + (change >> c) % (2U * levels + 1U);
                changed |= ((value < levels) ? 0U : (value - levels > 255U) ? 255U : value - levels) << c;
            }
            *pixel = (change >> 24U != 0U) ? changed : (*pixel == 0xFF000000U) ? 0xFFFFFFFFU : 0xFF000000U;
        }
    }
}

static void draw_page(const movie *m, uint32_t *p) {
    const titellus_rectangle all = {.width = m->width, .height = m->height};
    fill_box(m, p, all, next() | 0xE0E0E0U);
    draw_text(m, p, all);
    if (below(3U) == 0U) {
        draw_noise(m, p, any_box(m->width, m->height));
    }
}

static void draw_next(const movie *m, uint32_t *p, const uint32_t *before) {
    memcpy(p, before, (size_t)m->width * m->height * sizeof *p);
    const titellus_rectangle all = {.width = m->width, .height = m->height};
    const titellus_rectangle box = any_box(m->width, m->height);
    const uint32_t ground = before[(size_t)(m->height - 1U) * m->width];
    switch (below(KINDS)) {
    case 0U:
        break;
    case 1U:
        draw_letter(m, p, below(m->width), below(m->height), 1U + below(26U), 0x101010U);
        break;
    case 2U:
        fill_box(m, p, (titellus_rectangle){below(m->width), below(m->height), 2U, 14U}, next());
        fill_box(m, p, (titellus_rectangle){below(m->width), below(m->height), 9U, 3U}, next());
        fill_box(m, p, (titellus_rectangle){below(m->width), below(m->height), 1U, 1U}, next());
        fill_box(m, p, (titellus_rectangle){below(m->width), below(m->height), 1U, 9U}, next());
        break;
    case 3U:
    case 4U: {
        const uint32_t rows = 1U + below((m->height < 40U) ? m->height : 40U);
        const titellus_rectangle strip = {.top = m->height - rows, .width = m->width, .height = rows};
        move_box(m, p, before, all, 0, -(int32_t)rows);
        fill_box(m, p, strip, ground);
        draw_text(m, p, strip);
        break;
    }
    case 5U:
        move_box(m, p, before, box, (int32_t)below(41U) - 20, (int32_t)below(41U) - 20);
        break;
    case 6U:
        draw_noise(m, p, box);
        break;
    case 7U:
        fill_box(m, p, box, ground);
        draw_text(m, p, box);
        break;
    case 8U:
    case 9U:
        fade(m, p, (below(2U) == 0U) ? all : box);
        break;
    case 10U:
        change_a_little(m, p, (below(2U) == 0U) ? all : box, 1U + below(5U));
        break;
    default:
        draw_page(m, p);
        break;
    }
}

static movie draw_movie(uint32_t seed, uint32_t width, uint32_t height, uint32_t count) {
    movie m = {.width = width, .height = height, .count = count};
    random_state = seed * 7919U + 1U;
    for (uint32_t i = 0; i < count; ++i) {
        m.frames[i] = malloc((size_t)width * height * sizeof *m.frames[i]);
        CHECK(m.frames[i] != NULL);
        m.ticks[i] = 1U + below(4U);
        if (i == 0U) {
            draw_page(&m, m.frames[i]);
        } else {
            draw_next(&m, m.frames[i], m.frames[i - 1U]);
        }
    }
    return m;
}

static void free_movie(movie *m) {
    for (uint32_t i = 0; i < m->count; ++i) {
        free(m->frames[i]);
    }
}

static bool is_like(const movie *m, uint32_t i, uint32_t k) {
    return memcmp(m->frames[i], m->frames[k], (size_t)m->width * m->height * sizeof(uint32_t)) == 0;
}

static const titellus_layout layouts[LAYOUTS] = {TITELLUS_RGBX, TITELLUS_BGRX, TITELLUS_RGB, TITELLUS_BGR};

static uint32_t bytes_of(titellus_layout layout) {
    return (layout == TITELLUS_RGB || layout == TITELLUS_BGR) ? 3U : 4U;
}

/* In the order of the layout, with a fourth byte that means nothing. */
static void lay_out(const movie *m, uint32_t i, titellus_layout layout, size_t stride, uint8_t *to) {
    const bool is_swapped = layout == TITELLUS_BGRX || layout == TITELLUS_BGR;
    const uint32_t step = bytes_of(layout);
    for (uint32_t y = 0; y < m->height; ++y) {
        for (uint32_t x = 0; x < m->width; ++x) {
            const uint32_t pixel = m->frames[i][(size_t)y * m->width + x];
            uint8_t *p = to + y * stride + (size_t)x * step;
            p[is_swapped ? 2 : 0] = (uint8_t)pixel;
            p[1] = (uint8_t)(pixel >> 8U);
            p[is_swapped ? 0 : 2] = (uint8_t)(pixel >> 16U);
            if (step == 4U) {
                p[3] = (uint8_t)(x + y + i);
            }
        }
    }
}

static titellus_status record(const movie *m, titellus_layout layout, const titellus_options *options, uint32_t full,
                              bytes *file) {
    const titellus_recording recording = {
        .width = m->width,
        .height = m->height,
        .layout = layout,
        .ticks_per_second = 60U,
        .full_ticks = full,
        .loops = 3U,
    };
    const titellus_sink sink = {.write = take, .context = file};
    const size_t stride = (size_t)m->width * bytes_of(layout) + 5U;
    titellus_recorder *r = NULL;
    uint8_t *pixels = malloc(stride * m->height);
    CHECK(pixels != NULL);
    titellus_status status = titellus_recorder_open(&recording, options, &sink, &r);
    for (uint32_t i = 0; i < m->count && status == TITELLUS_OK; ++i) {
        lay_out(m, i, layout, stride, pixels);
        status = titellus_recorder_add(r, pixels, stride, m->ticks[i]);
        memset(pixels, 0, stride * m->height); /* nothing is read later */
    }
    status = (status == TITELLUS_OK) ? titellus_recorder_finish(r) : status;
    titellus_recorder_close(r);
    free(pixels);
    return status;
}

static bool shows(const movie *m, uint32_t i, const uint8_t *rgb) {
    for (size_t p = 0; p < (size_t)m->width * m->height; ++p) {
        const uint32_t pixel = m->frames[i][p];
        if (rgb[p * 3U] != (uint8_t)pixel || rgb[p * 3U + 1U] != (uint8_t)(pixel >> 8U) ||
            rgb[p * 3U + 2U] != (uint8_t)(pixel >> 16U)) {
            return false;
        }
    }
    return true;
}

/* Plays to the end, and gives how many frames of the movie were shown before that or an error. */
static titellus_status play(titellus_player *p, const movie *m, uint8_t *rgb, uint32_t *shown_frames) {
    const size_t stride = (size_t)m->width * 3U;
    uint64_t time = 0;
    uint32_t i = 0;
    titellus_status status = TITELLUS_OK;
    for (;;) {
        titellus_shown shown = {.is_end = false};
        status = titellus_player_next(p, rgb, stride, &shown);
        if (status != TITELLUS_OK || shown.is_end) {
            break;
        }
        CHECK(i < m->count);
        uint32_t ticks = m->ticks[i];
        uint32_t last = i + 1U;
        for (; last < m->count && is_like(m, i, last); ++last) {
            ticks += m->ticks[last];
        }
        CHECK(shown.start == time && shown.ticks == ticks);
        CHECK(shows(m, i, rgb));
        CHECK(shown.changed.left + shown.changed.width <= m->width);
        CHECK(shown.changed.top + shown.changed.height <= m->height);
        CHECK(i > 0U || (shown.changed.width == m->width && shown.changed.height == m->height));
        time += ticks;
        i = last;
    }
    *shown_frames = i;
    return status;
}

static uint8_t *new_rgb(const movie *m) {
    uint8_t *rgb = malloc((size_t)m->width * m->height * 3U);
    CHECK(rgb != NULL);
    return rgb;
}

static void check_seeks(titellus_player *p, const movie *m, uint8_t *rgb) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < m->count; ++i) {
        total += m->ticks[i];
    }
    for (uint32_t round = 0; round < 12U; ++round) {
        const uint32_t time = below(total + 2U);
        titellus_shown shown = {.is_end = false};
        CHECK(titellus_player_seek(p, time) == TITELLUS_OK);
        CHECK(titellus_player_next(p, rgb, (size_t)m->width * 3U, &shown) == TITELLUS_OK);
        CHECK(shown.is_end == (time >= total));
        uint32_t i = 0;
        for (uint32_t end = m->ticks[0]; end <= time && i + 1U < m->count; end += m->ticks[i]) {
            i += 1U;
        }
        CHECK(shown.is_end || (shown.start <= time && time < shown.start + shown.ticks && shows(m, i, rgb)));
    }
    CHECK(titellus_player_seek(p, 0U) == TITELLUS_OK);
}

static void check_movie(uint32_t seed) {
    random_state = seed + 1U;
    static const uint32_t sides[] = {1U, 7U, 63U, 64U, 65U, 130U, 200U, 300U, 520U};
    const uint32_t width = sides[below(9U)];
    const uint32_t height = sides[below(9U)];
    movie m = draw_movie(seed, width, height, 2U + below(14U));
    const uint32_t full = (seed % 3U == 0U) ? 6U : 0U;
    bytes file = {0};
    bytes other = {0};
    const titellus_options one = {.threads = 1U};
    const titellus_options many = {.threads = 4U};
    CHECK(record(&m, layouts[seed % LAYOUTS], &one, full, &file) == TITELLUS_OK);
    CHECK(record(&m, layouts[(seed + 2U) % LAYOUTS], &many, full, &other) == TITELLUS_OK);
    CHECK(file.size == other.size && memcmp(file.data, other.data, file.size) == 0);
    uint8_t *rgb = new_rgb(&m);
    titellus_player *p = NULL;
    uint32_t shown = 0;
    CHECK(titellus_player_open(file.data, file.size, (seed % 2U == 0U) ? &one : &many, TITELLUS_RGB, &p) ==
          TITELLUS_OK);
    const titellus_recording_info info = titellus_player_info(p);
    CHECK(info.width == width && info.height == height && info.ticks == 60U && info.seconds == 1U && info.loops == 3U);
    CHECK(play(p, &m, rgb, &shown) == TITELLUS_OK && shown == m.count);
    check_seeks(p, &m, rgb);
    CHECK(play(p, &m, rgb, &shown) == TITELLUS_OK && shown == m.count);
    titellus_player_close(p);
    titellus_info still;
    CHECK(titellus_read_info(file.data, file.size, &still) == TITELLUS_OK && !still.can_read);
    free(rgb);
    free(file.data);
    free(other.data);
    free_movie(&m);
}

/* Plays and goes about in a file that may be broken in any way. */
static void play_blindly(const uint8_t *file, size_t size, const titellus_options *options) {
    titellus_player *p = NULL;
    if (titellus_player_open(file, size, options, TITELLUS_BGRX, &p) != TITELLUS_OK) {
        return;
    }
    const titellus_recording_info info = titellus_player_info(p);
    if ((uint64_t)info.width * info.height < 1U << 20U) {
        const size_t stride = (size_t)info.width * 4U;
        uint8_t *pixels = malloc(stride * info.height);
        CHECK(pixels != NULL);
        titellus_shown shown = {.is_end = false};
        for (uint32_t i = 0; i < 40U && !shown.is_end; ++i) {
            if (titellus_player_next(p, pixels, stride, &shown) != TITELLUS_OK) {
                break;
            }
        }
        if (titellus_player_seek(p, below(40U)) == TITELLUS_OK) {
            (void)titellus_player_next(p, pixels, stride, &shown);
        }
        free(pixels);
    }
    titellus_player_close(p);
}

static void check_broken_files(uint32_t seed, uint32_t rounds) {
    movie m = draw_movie(seed, 200U, 130U, 9U);
    bytes file = {0};
    CHECK(record(&m, TITELLUS_BGRX, NULL, 7U, &file) == TITELLUS_OK);
    uint8_t *rgb = new_rgb(&m);
    const titellus_options one = {.threads = 1U};
    uint32_t most = 0;
    for (size_t size = 0; size < file.size; size += 1U + file.size / rounds) {
        uint8_t *part = malloc(size + 1U); /* of its own, so that reading behind the end is noticed */
        CHECK(part != NULL);
        memcpy(part, file.data, size);
        titellus_player *p = NULL;
        const titellus_status status = titellus_player_open(part, size, &one, TITELLUS_RGB, &p);
        if (status == TITELLUS_OK) {
            uint32_t shown = 0;
            CHECK(play(p, &m, rgb, &shown) == TITELLUS_CUT_OFF && shown >= most);
            most = shown;
        }
        titellus_player_close(p);
        free(part);
    }
    CHECK(most > 0U);
    uint8_t *broken = malloc(file.size);
    CHECK(broken != NULL);
    for (uint32_t i = 0; i < rounds; ++i) {
        memcpy(broken, file.data, file.size);
        for (uint32_t n = 1U + below(3U); n > 0U; --n) {
            broken[46U + below((uint32_t)file.size - 46U)] ^= (uint8_t)(1U << below(8U));
        }
        play_blindly(broken, file.size, &one);
    }
    free(broken);
    free(rgb);
    free(file.data);
    free_movie(&m);
}

typedef struct stopper {
    uint32_t left;
} stopper;

static bool ask(void *context) {
    stopper *s = context;
    if (s->left == 0U) {
        return true;
    }
    s->left -= 1U;
    return false;
}

static void check_stops(void) {
    movie m = draw_movie(11U, 300U, 200U, 6U);
    bytes file = {0};
    titellus_status status = TITELLUS_CANCELLED;
    for (uint32_t steps = 0; status != TITELLUS_OK; steps += 1U + steps / 8U) {
        stopper stop = {.left = steps};
        const titellus_options options = {.threads = 1U, .cancelled = ask, .cancel_context = &stop};
        file.size = 0;
        status = record(&m, TITELLUS_RGB, &options, 0U, &file);
        CHECK(status == TITELLUS_OK || status == TITELLUS_CANCELLED);
    }
    /* A player that was stopped goes on where it was. */
    uint8_t *rgb = new_rgb(&m);
    stopper stop = {.left = 0U};
    const titellus_options options = {.threads = 1U, .cancelled = ask, .cancel_context = &stop};
    titellus_player *p = NULL;
    stop.left = UINT32_MAX;
    CHECK(titellus_player_open(file.data, file.size, &options, TITELLUS_RGB, &p) == TITELLUS_OK);
    uint32_t stops = 0;
    uint64_t time = 0;
    for (uint32_t steps = 0;;) {
        titellus_shown shown;
        stop.left = steps;
        status = titellus_player_next(p, rgb, (size_t)m.width * 3U, &shown);
        if (status != TITELLUS_OK) {
            CHECK(status == TITELLUS_CANCELLED);
            stops += 1U;
            steps += 1U + steps / 4U;
            continue;
        }
        if (shown.is_end) {
            break;
        }
        CHECK(shown.start == time);
        time += shown.ticks;
        uint32_t i = 0;
        for (uint32_t end = m.ticks[0]; end <= shown.start; end += m.ticks[i]) {
            i += 1U;
        }
        CHECK(shows(&m, i, rgb));
        steps = 0;
    }
    CHECK(stops > 0U);
    titellus_player_close(p);
    /* Any limit of memory is enough or gives an error. */
    bool was_enough = false;
    for (size_t memory = 1U << 12U; memory < (size_t)1U << 28U; memory += memory / 3U) {
        const titellus_options tight = {.threads = 1U, .memory = memory};
        uint32_t shown = 0;
        status = titellus_player_open(file.data, file.size, &tight, TITELLUS_RGB, &p);
        if (status == TITELLUS_OK) {
            status = play(p, &m, rgb, &shown);
            titellus_player_close(p);
        }
        CHECK(status == TITELLUS_OK || (status == TITELLUS_TOO_LARGE && !was_enough));
        was_enough = status == TITELLUS_OK;
    }
    CHECK(was_enough);
    free(rgb);
    free(file.data);
    free_movie(&m);
}

static void check_calls(void) {
    uint8_t pixels[16 * 16 * 4] = {0};
    bytes file = {0};
    const titellus_sink sink = {.write = take, .context = &file};
    titellus_recording recording = {.width = 16U, .height = 16U, .layout = TITELLUS_BGRX, .ticks_per_second = 1000U};
    titellus_recorder *r = NULL;
    for (titellus_layout l = TITELLUS_RGB; l <= TITELLUS_GREY_ALPHA16 + 1; ++l) {
        const bool is_kept = l == TITELLUS_RGB || l == TITELLUS_RGBX || l == TITELLUS_BGR || l == TITELLUS_BGRX;
        recording.layout = l;
        CHECK(titellus_recorder_open(&recording, NULL, &sink, &r) == (is_kept ? TITELLUS_OK : TITELLUS_BAD_ARGUMENT));
        titellus_recorder_close(r);
        r = NULL;
    }
    CHECK(file.size == 0U);
    recording.layout = TITELLUS_BGRX;
    recording.width = 0U;
    CHECK(titellus_recorder_open(&recording, NULL, &sink, &r) == TITELLUS_BAD_ARGUMENT);
    recording.width = 16U;
    recording.ticks_per_second = 0U;
    CHECK(titellus_recorder_open(&recording, NULL, &sink, &r) == TITELLUS_BAD_ARGUMENT);
    recording.ticks_per_second = 1000U;
    CHECK(titellus_recorder_open(&recording, NULL, &sink, &r) == TITELLUS_OK);
    CHECK(titellus_recorder_finish(r) == TITELLUS_BAD_ARGUMENT); /* nothing to finish */
    CHECK(titellus_recorder_add(r, pixels, 64U, 0U) == TITELLUS_BAD_ARGUMENT);
    CHECK(titellus_recorder_add(r, pixels, 63U, 1U) == TITELLUS_BAD_ARGUMENT);
    /* More time than one frame can say is shared by two. */
    CHECK(titellus_recorder_add(r, pixels, 64U, UINT32_MAX) == TITELLUS_OK);
    CHECK(titellus_recorder_add(r, pixels, 64U, UINT32_MAX) == TITELLUS_OK);
    CHECK(titellus_recorder_add(r, pixels, 64U, 7U) == TITELLUS_OK);
    CHECK(titellus_recorder_finish(r) == TITELLUS_OK);
    CHECK(titellus_recorder_finish(r) == TITELLUS_BAD_ARGUMENT);
    CHECK(titellus_recorder_add(r, pixels, 64U, 1U) == TITELLUS_BAD_ARGUMENT);
    titellus_recorder_close(r);
    titellus_recorder_close(NULL);
    titellus_player_close(NULL);
    titellus_player *p = NULL;
    titellus_shown shown = {.is_end = false};
    for (titellus_layout l = TITELLUS_GREY; l <= TITELLUS_GREY_ALPHA16 + 1; ++l) {
        CHECK(titellus_player_open(file.data, file.size, NULL, l, &p) == TITELLUS_BAD_ARGUMENT);
    }
    CHECK(titellus_player_open(file.data, file.size, NULL, TITELLUS_RGBA, &p) == TITELLUS_OK);
    uint64_t time = 0;
    while (titellus_player_next(p, pixels, 64U, &shown) == TITELLUS_OK && !shown.is_end) {
        CHECK(shown.start == time && pixels[3] == 255U && pixels[0] == 0U);
        time += shown.ticks;
    }
    CHECK(shown.is_end && time == 2U * (uint64_t)UINT32_MAX + 7U);
    CHECK(titellus_player_next(p, pixels, 60U, &shown) == TITELLUS_BAD_ARGUMENT);
    titellus_player_close(p);
    /* A sink that is full, and a still picture. */
    file.size = 0;
    file.most = 60U;
    CHECK(titellus_recorder_open(&recording, NULL, &sink, &r) == TITELLUS_OK);
    CHECK(titellus_recorder_add(r, pixels, 64U, 1U) == TITELLUS_OK);
    CHECK(titellus_recorder_finish(r) == TITELLUS_SINK_FAILED);
    CHECK(titellus_recorder_add(r, pixels, 64U, 1U) == TITELLUS_SINK_FAILED);
    titellus_recorder_close(r);
    const titellus_picture picture = {
        .pixels = pixels, .stride = 64U, .width = 16U, .height = 16U, .layout = TITELLUS_BGRX};
    uint8_t *still = NULL;
    size_t size = 0;
    CHECK(titellus_write(&picture, NULL, &still, &size) == TITELLUS_OK);
    CHECK(titellus_player_open(still, size, NULL, TITELLUS_RGB, &p) == TITELLUS_UNSUPPORTED);
    CHECK(titellus_player_open(still, 1U, NULL, TITELLUS_RGB, &p) != TITELLUS_OK);
    titellus_free(still);
    free(file.data);
}

/* So many colours on a page that their numbers need more than the 16 bits that a recording promises. */
static void check_many_colours(void) {
    enum { SIDE = 1100, STEP = 5 };
    movie m = {.width = SIDE, .height = SIDE, .count = 2U, .ticks = {1U, 1U}};
    uint32_t colour = 1;
    for (uint32_t i = 0; i < m.count; ++i) {
        m.frames[i] = malloc((size_t)SIDE * SIDE * sizeof *m.frames[i]);
        CHECK(m.frames[i] != NULL);
        fill_box(&m, m.frames[i], (titellus_rectangle){.width = SIDE, .height = SIDE}, 0xFFFFFFU);
        for (uint32_t at = 0; at < SIDE * SIDE; at += (at % SIDE + STEP < SIDE) ? STEP : SIDE * STEP - at % SIDE) {
            m.frames[i][at] = 0xFF000000U | colour++ * 2654435761U >> 8U;
        }
    }
    bytes file = {0};
    CHECK(record(&m, TITELLUS_RGB, NULL, 0U, &file) == TITELLUS_OK);
    uint8_t *rgb = new_rgb(&m);
    titellus_player *p = NULL;
    uint32_t shown = 0;
    CHECK(titellus_player_open(file.data, file.size, NULL, TITELLUS_RGB, &p) == TITELLUS_OK);
    CHECK(play(p, &m, rgb, &shown) == TITELLUS_OK && shown == m.count);
    titellus_player_close(p);
    free(rgb);
    free(file.data);
    free_movie(&m);
}

/* A film without any order costs what its changes do, and not what its pixels do. */
static void check_film(void) {
    enum { WIDTH = 300, HEIGHT = 200, FRAMES = 12 };
    movie m = {.width = WIDTH, .height = HEIGHT};
    const titellus_rectangle all = {.width = WIDTH, .height = HEIGHT};
    size_t first = 0;
    bytes file = {0};
    random_state = 5U;
    for (uint32_t i = 0; i < FRAMES; ++i) {
        m.ticks[i] = 1U + i % 3U;
        m.frames[i] = malloc((size_t)WIDTH * HEIGHT * sizeof *m.frames[i]);
        CHECK(m.frames[i] != NULL);
        if (i == 0U) {
            for (uint32_t at = 0; at < WIDTH * HEIGHT; ++at) {
                m.frames[0][at] = next() | 0xFF000000U;
            }
        } else {
            memcpy(m.frames[i], m.frames[i - 1U], (size_t)WIDTH * HEIGHT * sizeof *m.frames[i]);
            change_a_little(&m, m.frames[i], all, 1U);
        }
        m.count = i + 1U;
        file.size = 0;
        if (i == 0U || i + 1U == FRAMES) {
            CHECK(record(&m, TITELLUS_BGRX, NULL, 0U, &file) == TITELLUS_OK);
            first = (i == 0U) ? file.size : first;
        }
    }
    CHECK(file.size < first * (FRAMES / 2U));
    uint8_t *rgb = new_rgb(&m);
    titellus_player *p = NULL;
    uint32_t shown = 0;
    CHECK(titellus_player_open(file.data, file.size, NULL, TITELLUS_RGB, &p) == TITELLUS_OK);
    CHECK(play(p, &m, rgb, &shown) == TITELLUS_OK && shown == m.count);
    check_seeks(p, &m, rgb);
    titellus_player_close(p);
    free(rgb);
    free(file.data);
    free_movie(&m);
}

/* A page of noise that moves up by a row with each frame. */
static uint32_t moving_pixel(uint32_t frame, uint32_t x, uint32_t y) {
    return ((y + frame) * 7919U + x + 1U) * 2654435761U >> 9U & 0xFFFFFFU;
}

static void check_moving(titellus_player *p, uint32_t frame, uint32_t width, uint32_t height) {
    uint8_t *rgb = malloc((size_t)width * height * 3U);
    CHECK(rgb != NULL);
    titellus_shown shown;
    CHECK(titellus_player_seek(p, frame) == TITELLUS_OK);
    CHECK(titellus_player_next(p, rgb, (size_t)width * 3U, &shown) == TITELLUS_OK);
    CHECK(!shown.is_end && shown.start == frame && shown.ticks == 1U);
    for (uint32_t i = 0; i < width * height; ++i) {
        const uint32_t pixel = moving_pixel(frame, i % width, i / width);
        CHECK(rgb[i * 3U] == (pixel & 255U) && rgb[i * 3U + 1U] == (pixel >> 8U & 255U) &&
              rgb[i * 3U + 2U] == pixel >> 16U);
    }
    free(rgb);
}

static bool plays_within(const bytes *file, size_t memory, uint32_t count, uint8_t *rgb, size_t stride) {
    const titellus_options options = {.threads = 1U, .memory = memory};
    titellus_player *p = NULL;
    titellus_shown shown = {.is_end = false};
    titellus_status status = titellus_player_open(file->data, file->size, &options, TITELLUS_RGB, &p);
    for (uint32_t i = 0; status == TITELLUS_OK && i < count; ++i) {
        status = titellus_player_next(p, rgb, stride, &shown);
    }
    titellus_player_close(p);
    CHECK(status == TITELLUS_OK || status == TITELLUS_TOO_LARGE);
    return status == TITELLUS_OK;
}

/*
 * Goes about in a recording of so many frames, all of which cover the picture and cut patches from others, or from
 * sheets. The least memory that it can be played with has to do.
 */
static void check_long(uint32_t full_ticks, uint32_t count, uint32_t width, uint32_t height) {
    enum { STEP = 1 << 12 };
    uint32_t *pixels = malloc((size_t)width * height * sizeof *pixels);
    uint8_t *rgb = malloc((size_t)width * height * 3U);
    CHECK(pixels != NULL && rgb != NULL);
    bytes file = {0};
    const titellus_recording recording = {
        .width = width, .height = height, .layout = TITELLUS_RGBX, .ticks_per_second = 60U, .full_ticks = full_ticks};
    const titellus_options one = {.threads = 1U};
    const titellus_sink sink = {.write = take, .context = &file};
    titellus_recorder *r = NULL;
    CHECK(titellus_recorder_open(&recording, &one, &sink, &r) == TITELLUS_OK);
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t at = 0; at < width * height; ++at) {
            pixels[at] = moving_pixel(i, at % width, at / width);
        }
        CHECK(titellus_recorder_add(r, (const uint8_t *)pixels, (size_t)width * sizeof *pixels, 1U) == TITELLUS_OK);
    }
    CHECK(titellus_recorder_finish(r) == TITELLUS_OK);
    titellus_recorder_close(r);
    size_t less = 0;
    size_t memory = 1U << 24U;
    CHECK(plays_within(&file, memory, count, rgb, (size_t)width * 3U));
    while (memory - less > STEP) {
        const size_t between = less + (memory - less) / 2U;
        const bool does = plays_within(&file, between, count, rgb, (size_t)width * 3U);
        less = does ? less : between;
        memory = does ? between : memory;
    }
    const titellus_options tight = {.threads = 1U, .memory = memory};
    titellus_player *p = NULL;
    CHECK(titellus_player_open(file.data, file.size, &tight, TITELLUS_RGB, &p) == TITELLUS_OK);
    check_moving(p, count - 1U, width, height);
    check_moving(p, count / 2U, width, height);
    check_moving(p, count / 2U + 1U, width, height);
    check_moving(p, count - 2U, width, height);
    check_moving(p, 0U, width, height);
    check_moving(p, count - 1U, width, height);
    check_moving(p, 0U, width, height);
    titellus_player_close(p);
    free(pixels);
    free(rgb);
    free(file.data);
}

/* A model of the slots, by which animations are made that use them in every way that the player knows. */
typedef struct model {
    uint32_t *slots[4]; /* null for an empty one */
    bool is_early[4];
    movie shown;
} model;

enum {
    MADE_WIDTH = 150,
    MADE_HEIGHT = 90,
    MADE_PIXELS = MADE_WIDTH * MADE_HEIGHT,
};

/* Codes a frame of random size and place, and does the same to the model. */
static void add_made(model *w, tit_bits *file, uint32_t ticks, bool is_last) {
    uint32_t *canvas = calloc(MADE_PIXELS, sizeof *canvas);
    const movie size = {.width = MADE_WIDTH, .height = MADE_HEIGHT};
    CHECK(canvas != NULL);
    for (uint32_t i = 0; i < MADE_PIXELS; ++i) {
        canvas[i] = 0xFF000000U;
    }
    const uint32_t from = 1U + below(3U);
    tit_showing showing = {.ticks = ticks, .is_last = is_last, .slot = 1U + below(3U), .below = 1U + below(3U)};
    showing.is_placed = below(3U) != 0U && !(w->slots[showing.below] != NULL && w->is_early[showing.below]);
    showing.keeps_itself = !showing.is_placed && !is_last && below(2U) == 0U;
    titellus_rectangle box = {.width = MADE_WIDTH, .height = MADE_HEIGHT};
    if (showing.is_placed) {
        box = any_box(MADE_WIDTH, MADE_HEIGHT);
        if (w->slots[showing.below] != NULL) {
            memcpy(canvas, w->slots[showing.below], MADE_PIXELS * sizeof *canvas);
        }
    }
    /* A placed frame may begin outside of the picture. */
    const uint32_t outside = showing.is_placed ? below(20U) : 0U;
    const uint32_t width = box.width + ((box.left == 0U) ? outside : 0U);
    showing.left = (box.left == 0U) ? 0U - outside : box.left;
    showing.top = box.top;
    movie own = {.width = width, .height = box.height};
    uint32_t *pixels = malloc((size_t)width * box.height * sizeof *pixels);
    CHECK(pixels != NULL);
    draw_noise(&own, pixels, (titellus_rectangle){.width = width, .height = box.height});
    tit_move move = {0};
    tit_moves moves = {.items = &move, .count = 1U};
    const bool cuts = w->slots[from] != NULL && w->is_early[from] && showing.left < MADE_WIDTH && below(2U) == 0U;
    if (cuts) {
        const titellus_rectangle cut = any_box(box.width, box.height);
        move = (tit_move){.width = cut.width, .height = cut.height};
        move.x = cut.left + (showing.is_placed ? box.left : 0U);
        move.y = cut.top + (showing.is_placed ? box.top : 0U);
        move.from_x = below(MADE_WIDTH - cut.width + 1U);
        move.from_y = below(MADE_HEIGHT - cut.height + 1U);
    }
    for (uint32_t y = 0; y < box.height; ++y) {
        for (uint32_t x = 0; x < box.width; ++x) {
            canvas[(size_t)(box.top + y) * MADE_WIDTH + box.left + x] =
                pixels[(size_t)y * width + (width - box.width) + x];
        }
    }
    for (uint32_t y = 0; cuts && y < move.height; ++y) {
        for (uint32_t x = 0; x < move.width; ++x) {
            canvas[(size_t)(move.y + y) * size.width + move.x + x] =
                w->slots[from][(size_t)(move.from_y + y) * size.width + move.from_x + x];
        }
    }
    const tit_reframing how = {
        .showing = showing, .moves = cuts ? &moves : NULL, .moves_slot = from, .sheet_slots = 1U};
    const titellus_picture picture = {.pixels = (const uint8_t *)pixels,
                                      .stride = (size_t)width * 4U,
                                      .width = width,
                                      .height = box.height,
                                      .layout = TITELLUS_RGBX};
    uint8_t *still = NULL;
    size_t still_size = 0;
    tit_waiting_frame waiting = {.showing = {0}};
    bool fits = false;
    CHECK(titellus_write(&picture, NULL, &still, &still_size) == TITELLUS_OK);
    CHECK(tit_reframe(still, still_size, &how, file, &waiting, &fits) == TITELLUS_OK && fits);
    CHECK(tit_put_waiting(file, &waiting));
    titellus_free(still);
    tit_drop(waiting.body.data);
    free(pixels);
    if (!is_last) {
        free(w->slots[showing.slot]);
        w->slots[showing.slot] = malloc(MADE_PIXELS * sizeof *canvas);
        CHECK(w->slots[showing.slot] != NULL);
        memcpy(w->slots[showing.slot], canvas, MADE_PIXELS * sizeof *canvas);
        w->is_early[showing.slot] = showing.keeps_itself;
    }
    if (ticks > 0U || is_last) {
        w->shown.ticks[w->shown.count] = ticks;
        w->shown.frames[w->shown.count++] = canvas;
    } else {
        free(canvas);
    }
}

/* Appends a grey picture as a frame. */
static void add_flat(tit_bits *file, tit_showing showing) {
    static uint32_t pixels[MADE_PIXELS];
    for (uint32_t i = 0; i < MADE_PIXELS; ++i) {
        pixels[i] = 0xFF101010U;
    }
    const titellus_picture picture = {.pixels = (const uint8_t *)pixels,
                                      .stride = MADE_WIDTH * sizeof *pixels,
                                      .width = MADE_WIDTH,
                                      .height = MADE_HEIGHT,
                                      .layout = TITELLUS_RGBX};
    const tit_reframing how = {.showing = showing, .sheet_slots = 1U};
    uint8_t *still = NULL;
    size_t size = 0;
    tit_waiting_frame waiting = {.showing = {0}};
    bool fits = false;
    CHECK(titellus_write(&picture, NULL, &still, &size) == TITELLUS_OK);
    CHECK(tit_reframe(still, size, &how, file, &waiting, &fits) == TITELLUS_OK && fits);
    CHECK(tit_put_waiting(file, &waiting));
    titellus_free(still);
    tit_drop(waiting.body.data);
}

/* A frame that is added in another way than the recorder does it might have samples that are cut off unseen. */
static void check_other_sums(void) {
    static uint8_t rgb[MADE_PIXELS * 3];
    const tit_recording_header header = {.width = MADE_WIDTH, .height = MADE_HEIGHT, .ticks_per_second = 60U};
    tit_bits file = {0};
    CHECK(tit_put_recording_header(&file, &header));
    add_flat(&file, (tit_showing){.ticks = 1U, .slot = 1U});
    add_flat(&file, (tit_showing){.ticks = 1U, .is_last = true, .is_added = true, .below = 1U});
    titellus_player *p = NULL;
    titellus_shown shown;
    CHECK(titellus_player_open(file.data, file.len, NULL, TITELLUS_RGB, &p) == TITELLUS_OK);
    CHECK(titellus_player_next(p, rgb, (size_t)MADE_WIDTH * 3U, &shown) == TITELLUS_OK && rgb[0] == 0x10U);
    CHECK(titellus_player_next(p, rgb, (size_t)MADE_WIDTH * 3U, &shown) == TITELLUS_UNSUPPORTED);
    titellus_player_close(p);
    tit_drop(file.data);
}

static void check_made(uint32_t seed) {
    model w = {.shown = {.width = MADE_WIDTH, .height = MADE_HEIGHT}};
    tit_bits file = {0};
    random_state = seed * 31U + 7U;
    const tit_recording_header header = {
        .width = MADE_WIDTH, .height = MADE_HEIGHT, .ticks_per_second = 60U, .loops = 3U};
    CHECK(tit_put_recording_header(&file, &header));
    const uint32_t count = 3U + below(12U);
    for (uint32_t i = 0; i < count; ++i) {
        add_made(&w, &file, (below(3U) == 0U) ? 0U : 1U + below(3U), i + 1U == count);
    }
    uint8_t *rgb = new_rgb(&w.shown);
    titellus_player *p = NULL;
    uint32_t shown = 0;
    CHECK(titellus_player_open(file.data, file.len, NULL, TITELLUS_RGB, &p) == TITELLUS_OK);
    CHECK(play(p, &w.shown, rgb, &shown) == TITELLUS_OK && shown == w.shown.count);
    CHECK(titellus_player_seek(p, 0U) == TITELLUS_OK);
    uint32_t total = 0;
    for (uint32_t i = 0; i < w.shown.count; ++i) {
        total += w.shown.ticks[i];
    }
    for (uint32_t i = 0; i < 8U && total > 0U; ++i) {
        const uint32_t time = below(total);
        titellus_shown s;
        CHECK(titellus_player_seek(p, time) == TITELLUS_OK);
        CHECK(titellus_player_next(p, rgb, MADE_WIDTH * 3U, &s) == TITELLUS_OK && s.start <= time);
        uint32_t k = 0;
        for (uint32_t end = w.shown.ticks[0]; end <= time; end += w.shown.ticks[k]) {
            k += 1U;
        }
        CHECK(shows(&w.shown, k, rgb));
    }
    titellus_player_close(p);
    free(rgb);
    tit_drop(file.data);
    free_movie(&w.shown);
    for (uint32_t i = 0; i < 4U; ++i) {
        free(w.slots[i]);
    }
}

/*
 * Arguments: the first number, how many recordings and broken files there are, and a step. Any but 1 leaves out a film
 * and the longest recording, and makes the next one shorter.
 */
int main(int argc, char **argv) {
    const uint32_t first = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 10) : 1U;
    const uint32_t movies = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 10) : 60U;
    const uint32_t broken = (argc > 3) ? (uint32_t)strtoul(argv[3], NULL, 10) : 150U;
    const uint32_t step = (argc > 4) ? (uint32_t)strtoul(argv[4], NULL, 10) : 1U;
    CHECK(step > 0U);
    check_calls();
    check_many_colours();
    check_other_sums();
    check_long(1U, 700U / step, 72U, 80U);
    if (step == 1U) {
        check_film();
        check_long(1300U, 2590U, 72U, 80U); /* so many without a full one behind it that some starts are forgotten */
    }
    check_long(1300U, 3U, 256U, 256U); /* where the first frame needs the most */
    for (uint32_t i = 0; i < movies; ++i) {
        check_movie(first + i);
        check_made(first + i);
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        check_broken_files(first + i, broken);
    }
    check_stops();
    return 0;
}
