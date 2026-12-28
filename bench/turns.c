#include "turns.h"

#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <math.h>
#include <omp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "place.h"

enum {
    WATCHDOG_MS = 120000, /* for loading and for the comparison */
    GRACE_MS = 500, /* the child measures the calls itself, so the parent may end it a little late */
};

typedef enum stage {
    STAGE_LOADED,
    STAGE_CODED,
    STAGE_DONE,
} stage;

/* What a child tells its parent. */
typedef struct report {
    stage stage;
    turn_sample sample;
} report;

typedef enum arrival {
    ARRIVED,
    LATE,
    GONE,
} arrival;

static const char *const status_names[] = {
    [TURN_OK] = "ok",
    [TURN_FAILED] = "failed",
    [TURN_UNSUPPORTED] = "unsupported",
    [TURN_WRONG_PIXELS] = "wrong-pixels",
    [TURN_TOO_SLOW] = "too-slow",
    [TURN_CRASHED] = "crashed",
    [TURN_STUCK_LOADING] = "stuck-loading",
    [TURN_STUCK_CHECKING] = "stuck-checking",
};
static_assert(sizeof status_names / sizeof *status_names == TURN_STUCK_CHECKING + 1, "status_names length");

const char *turn_status_name(turn_status status) {
    return status_names[status];
}

double turn_load(void) {
    double load = NAN;
    return getloadavg(&load, 1) == 1 ? load : NAN;
}

static double clock_ms(clockid_t id) {
    struct timespec t;
    clock_gettime(id, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static turn_time time_now(void) {
    return (turn_time){
        .wall = clock_ms(CLOCK_MONOTONIC),
        .cpu = clock_ms(CLOCK_PROCESS_CPUTIME_ID),
    };
}

static turn_time time_since(turn_time start) {
    turn_time now = time_now();
    return (turn_time){
        .wall = now.wall - start.wall,
        .cpu = now.cpu - start.cpu,
    };
}

/*
 * A call must not find what the one before it left behind: threads of OpenMP that wait for more work, or free memory
 * that is already in place.
 */
static void forget(void) {
    omp_pause_resource_all(omp_pause_hard);
    malloc_trim(0);
}

static turn_status status_of(bench_status status) {
    return status == BENCH_OK ? TURN_OK : status == BENCH_UNSUPPORTED ? TURN_UNSUPPORTED : TURN_FAILED;
}

static turn_status compare(const bench_entry *entry, const bench_picture *picture, const bench_decoded *got) {
    char why[BENCH_WHY_SIZE] = "the size is wrong";
    if (got->width == picture->width && got->height == picture->height &&
        bench_picture_same(picture, got->pixels.data, got->channels, why)) {
        return TURN_OK;
    }
    fprintf(stderr, "bench: %s: %s\n", entry->name, why);
    return TURN_WRONG_PIXELS;
}

static turn_sample code(const bench_entry *entry, bench_task *task, double limit_ms, bench_decoded *decoded) {
    const bench_codec *codec = entry->codec;
    turn_sample sample = {0};
    bench_bytes file = {0};
    task->threads = bench_at_most(entry->threads, codec->write_most);
    forget();
    turn_time start = time_now();
    sample.status = status_of(codec->write(task, &file));
    sample.write = time_since(start);
    sample.bytes = file.size;
    if (sample.status != TURN_OK) {
        return sample;
    }
    if (sample.write.wall > limit_ms) {
        sample.status = TURN_TOO_SLOW;
        return sample;
    }
    task->threads = bench_at_most(entry->threads, codec->read_most);
    forget();
    start = time_now();
    sample.status = status_of(codec->read(task, &file, decoded));
    sample.read = time_since(start);
    if (sample.status != TURN_OK) {
        fprintf(stderr, "bench: %s cannot read its own file\n", entry->name);
    } else if (sample.write.wall + sample.read.wall > limit_ms) {
        sample.status = TURN_TOO_SLOW;
    }
    return sample;
}

static void tell(int parent, stage at, const turn_sample *sample) {
    report message = {.stage = at, .sample = *sample};
    if (write(parent, &message, sizeof message) != (ssize_t)sizeof message) {
        _exit(1);
    }
}

/* Libraries that keep files of their own look for a place in these variables. */
static bool move_to(const char *directory) {
    static const char *const names[] = {"HOME", "TMPDIR", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        if (setenv(names[i], directory, 1) != 0) {
            return false;
        }
    }
    return chdir(directory) == 0;
}

static _Noreturn void child_main(const bench_entry *entry, const bench_picture *picture, const char *directory,
                                 double limit_ms, int parent) {
    turn_sample sample = {.status = TURN_FAILED};
    bench_decoded decoded = {0};
    bench_task task = {
        .picture = picture,
        .directory = directory,
        .context = entry->context,
        .level = entry->level,
    };
    if (!move_to(directory) || (entry->codec->load != NULL && !entry->codec->load(entry->context))) {
        tell(parent, STAGE_DONE, &sample);
        _exit(1);
    }
    tell(parent, STAGE_LOADED, &sample);
    sample = code(entry, &task, limit_ms, &decoded);
    tell(parent, STAGE_CODED, &sample);
    if (sample.status == TURN_OK) {
        sample.status = compare(entry, picture, &decoded);
    }
    tell(parent, STAGE_DONE, &sample);
    _exit(0);
}

static arrival hear(int child, double wait_ms, report *message) {
    double end = clock_ms(CLOCK_MONOTONIC) + wait_ms;
    struct pollfd wait = {.fd = child, .events = POLLIN};
    for (;;) {
        double left = ceil(end - clock_ms(CLOCK_MONOTONIC));
        int ready = poll(&wait, 1, left > 0 ? (int)left : 0);
        if (ready == 0) {
            return LATE;
        }
        if (ready > 0) {
            return read(child, message, sizeof *message) == (ssize_t)sizeof *message ? ARRIVED : GONE;
        }
        if (errno != EINTR) {
            return GONE;
        }
    }
}

static turn_sample listen_to(int child, double limit_ms) {
    const struct {
        double wait_ms;
        turn_status late;
    } stages[] = {
        [STAGE_LOADED] = {WATCHDOG_MS, TURN_STUCK_LOADING},
        [STAGE_CODED] = {limit_ms + GRACE_MS, TURN_TOO_SLOW},
        [STAGE_DONE] = {WATCHDOG_MS, TURN_STUCK_CHECKING},
    };
    report message = {0};
    for (size_t i = 0; i < sizeof stages / sizeof *stages; ++i) {
        arrival how = hear(child, stages[i].wait_ms, &message);
        if (how != ARRIVED) {
            return (turn_sample){.status = how == LATE ? stages[i].late : TURN_CRASHED};
        }
        if (message.stage == STAGE_DONE) {
            break;
        }
    }
    return message.sample;
}

turn_sample turn_take(const bench_entry *entry, const bench_picture *picture, const turn_limits *limits) {
    turn_sample sample = {.status = TURN_FAILED};
    double limit_ms = limits->seconds * 1e3;
    int answers[2];
    const char *directory = place_make();
    if (directory == NULL || pipe(answers) != 0) {
        fprintf(stderr, "bench: cannot start a process for %s: %s\n", entry->name, strerror(errno));
        place_clear();
        return sample;
    }
    fflush(NULL);
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) {
            _exit(1);
        }
        close(answers[0]);
        setrlimit(RLIMIT_DATA, &(struct rlimit){.rlim_cur = limits->memory, .rlim_max = limits->memory});
        child_main(entry, picture, directory, limit_ms, answers[1]);
    }
    close(answers[1]);
    if (pid > 0) {
        sample = listen_to(answers[0], limit_ms);
        sample.load = turn_load();
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
    close(answers[0]);
    place_clear();
    return sample;
}

size_t turn_order(uint32_t round, uint32_t rounds, size_t count, size_t place) {
    size_t step = count > rounds ? count / rounds : 1;
    size_t start = round * step % count;
    return round % 2 == 0 ? (start + place) % count : (start + count - place) % count;
}
