#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../bench.h"

/*
 * Prints for every entry how many threads it may use for writing and for reading, and how many lived at once beside
 * that of the caller, or that the entry takes too long. The codecs start theirs through the function below, which takes
 * the place of the system's.
 */
enum {
    WIDTH = 1300,
    HEIGHT = 1100,
    MOST_CHILDREN = 4,
    MOST_SECONDS = 4,
};

typedef int (*create_function)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

typedef struct work {
    void *(*run)(void *);
    void *argument;
} work;

static char slow_line[256]; /* what a child says when its time is up */
static atomic_int living;
static atomic_int peak;

static void leave(void *nothing) {
    (void)nothing;
    atomic_fetch_sub(&living, 1);
}

static void *run_counted(void *argument) {
    work todo = *(work *)argument;
    void *result = NULL;
    free(argument);
    pthread_cleanup_push(leave, NULL);
    result = todo.run(todo.argument);
    pthread_cleanup_pop(1);
    return result;
}

int pthread_create(pthread_t *restrict thread, const pthread_attr_t *restrict attributes, void *(*run)(void *),
                   void *restrict argument) {
    create_function create = NULL;
    void *symbol = dlsym(RTLD_NEXT, "pthread_create");
    memcpy(&create, &symbol, sizeof create);
    work *todo = malloc(sizeof *todo);
    if (todo == NULL) {
        return 1;
    }
    *todo = (work){.run = run, .argument = argument};
    int now = atomic_fetch_add(&living, 1) + 1;
    for (int seen = atomic_load(&peak); now > seen && !atomic_compare_exchange_weak(&peak, &seen, now);) {
    }
    int error = create(thread, attributes, run_counted, todo);
    if (error != 0) {
        atomic_fetch_sub(&living, 1);
        free(todo);
    }
    return error;
}

static void give_up(int number) {
    (void)number;
    _exit(write(STDOUT_FILENO, slow_line, strlen(slow_line)) < 0);
}

static _Noreturn void count(const bench_entry *entry, const bench_picture *picture, const char *directory) {
    uint32_t writers = bench_at_most(entry->threads, entry->codec->write_most);
    uint32_t readers = bench_at_most(entry->threads, entry->codec->read_most);
    char own[] = "XXXXXXXX";
    bench_task task = {.picture = picture, .level = entry->level, .threads = writers};
    bench_bytes file = {0};
    bench_decoded got = {0};
    char place[4096];
    snprintf(slow_line, sizeof slow_line, "%s@%u\tslow\n", entry->name, entry->threads);
    signal(SIGALRM, give_up);
    alarm(MOST_SECONDS);
    snprintf(place, sizeof place, "%s/%s", directory, own);
    task.directory = mkdtemp(place);
    if (task.directory == NULL || entry->codec->write(&task, &file) != BENCH_OK) {
        _exit(1);
    }
    int writing = atomic_load(&peak);
    /* Threads of a pool end by themselves a little after the call. */
    for (int i = 0; i < 100 && atomic_load(&living) > 0; ++i) {
        usleep(1000);
    }
    int left = atomic_load(&living);
    atomic_store(&peak, left);
    task.threads = readers;
    if (entry->codec->read(&task, &file, &got) != BENCH_OK) {
        _exit(1);
    }
    printf("%s@%u\t%u\t%d\t%u\t%d\n", entry->name, entry->threads, writers, writing, readers,
           atomic_load(&peak) - left);
    fflush(stdout);
    _exit(0);
}

int main(int argc, char **argv) {
    static uint8_t pixels[WIDTH * HEIGHT * 3];
    bench_picture picture = {.pixels = pixels, .size = sizeof pixels, .width = WIDTH, .height = HEIGHT, .channels = 3};
    int children = 0;
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof pixels; ++i) {
        pixels[i] = (uint8_t)((i / 3 % WIDTH) * (i / 3 / WIDTH) / 900 + i % 3);
    }
    for (size_t i = 0; i < bench_table_count; ++i) {
        fflush(stdout);
        if (fork() == 0) {
            count(&bench_table[i], &picture, argv[1]);
        }
        if (++children == MOST_CHILDREN) {
            wait(NULL);
            children -= 1;
        }
    }
    while (wait(NULL) > 0) {
    }
    return 0;
}
