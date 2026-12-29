#include "read_touch.h"

#include <stdatomic.h>

#include <pthread.h>

#define PAGE ((size_t)1 << 21U) /* a large page of the system */

struct tit_touch {
    uint8_t *origin;
    size_t step;
    size_t before; /* from the end of the first page that rows run away from to origin */
    uint32_t rows;
    uint32_t pages;
    bool runs_back; /* rows lie at falling places */
    _Atomic bool is_stopped;
    _Atomic bool is_ahead; /* a thread is in tit_touch_next, and guards next */
    uint32_t next; /* all pages before it are taken */
    pthread_mutex_t lock; /* for those that wait for a page */
    pthread_cond_t wake;
    _Atomic uint8_t states[]; /* a tit_page_state for each page */
};

uint32_t tit_touch_page(const tit_touch *t, uint32_t row) {
    return (t->step >= PAGE) ? row : (uint32_t)((t->before + row * t->step) / PAGE);
}

/* The first row that begins in a page. */
static uint32_t row_of_page(const tit_touch *t, uint32_t page) {
    if (page == 0U || t->step >= PAGE) {
        return page;
    }
    return (uint32_t)((page * PAGE - t->before + t->step - 1U) / t->step);
}

tit_touch *tit_touch_open(tit_guard *guard, uint8_t *origin, ptrdiff_t step, uint32_t rows) {
    const bool runs_back = step < 0;
    const size_t length = runs_back ? (size_t)-step : (size_t)step;
    const size_t place = (uintptr_t)origin % PAGE;
    const tit_touch t = {
        .origin = origin,
        .step = length,
        .before = runs_back ? PAGE - 1U - place : place,
        .rows = rows,
        .runs_back = runs_back,
    };
    const uint32_t pages = tit_touch_page(&t, rows - 1U) + 1U;
    tit_touch *touch = tit_guard_calloc(guard, 1U, sizeof *touch + pages * sizeof touch->states[0]);
    if (touch != NULL) {
        touch->origin = origin;
        touch->step = t.step;
        touch->before = t.before;
        touch->rows = rows;
        touch->pages = pages;
        touch->runs_back = runs_back;
        pthread_mutex_init(&touch->lock, NULL);
        pthread_cond_init(&touch->wake, NULL);
    }
    return touch;
}

void tit_touch_close(tit_guard *guard, tit_touch *touch) {
    if (touch != NULL) {
        pthread_cond_destroy(&touch->wake);
        pthread_mutex_destroy(&touch->lock);
        tit_guard_free(guard, touch);
    }
}

/* False when another thread has taken the page. */
static bool touch_page(tit_touch *t, uint32_t page) {
    uint8_t state = TIT_PAGE_NEW;
    if (!atomic_compare_exchange_strong(&t->states[page], &state, TIT_PAGE_BUSY)) {
        return false;
    }
    const size_t from_origin = row_of_page(t, page) * t->step;
    *(volatile uint8_t *)(t->runs_back ? t->origin - from_origin : t->origin + from_origin) = 0U;
    atomic_store_explicit(&t->states[page], TIT_PAGE_READY, memory_order_release);
    pthread_mutex_lock(&t->lock);
    pthread_cond_broadcast(&t->wake);
    pthread_mutex_unlock(&t->lock);
    return true;
}

bool tit_touch_next(tit_touch *t) {
    if (t == NULL || atomic_load(&t->is_stopped) || atomic_exchange(&t->is_ahead, true)) {
        return false;
    }
    bool was_new = false;
    while (!was_new && t->next < t->pages) {
        was_new = touch_page(t, t->next);
        t->next += 1U;
    }
    atomic_store(&t->is_ahead, false);
    return was_new;
}

void tit_touch_stop(tit_touch *t) {
    if (t != NULL) {
        atomic_store(&t->is_stopped, true);
    }
}

static tit_page_state state_of(tit_touch *t, uint32_t page) {
    return (tit_page_state)atomic_load_explicit(&t->states[page], memory_order_acquire);
}

tit_page_state tit_touch_state(tit_touch *t, uint32_t top, uint32_t bottom) {
    tit_page_state least = TIT_PAGE_READY;
    if (t == NULL) {
        return least;
    }
    const uint32_t last = tit_touch_page(t, bottom - 1U);
    for (uint32_t p = tit_touch_page(t, top); p <= last; ++p) {
        const tit_page_state state = state_of(t, p);
        least = (state < least) ? state : least;
    }
    return least;
}

void tit_touch_rows(tit_touch *t, uint32_t top, uint32_t bottom) {
    if (t == NULL) {
        return;
    }
    const uint32_t last = tit_touch_page(t, bottom - 1U);
    for (uint32_t p = tit_touch_page(t, top); p <= last; ++p) {
        if (state_of(t, p) == TIT_PAGE_READY || touch_page(t, p)) {
            continue;
        }
        pthread_mutex_lock(&t->lock);
        while (state_of(t, p) != TIT_PAGE_READY) {
            pthread_cond_wait(&t->wake, &t->lock);
        }
        pthread_mutex_unlock(&t->lock);
    }
}
