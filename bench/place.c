#include "place.h"

#include <errno.h>
#include <ftw.h>
#include <linux/magic.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

enum {
    MOST_OPEN = 16,
};

static char base[] = "/dev/shm/titellus-bench-XXXXXX";
static char place[sizeof base + 8];

static int remove_one(const char *path, const struct stat *info, int kind, struct FTW *at) {
    (void)info;
    (void)kind;
    (void)at;
    return remove(path);
}

static void remove_tree(const char *path) {
    nftw(path, remove_one, MOST_OPEN, FTW_DEPTH | FTW_PHYS);
}

/* Every child of the bench holds the writing end of the pipe, so the pipe ends when the last of them is gone. */
static _Noreturn void wait_and_remove(int ended) {
    char byte = 0;
    setsid();
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
    while (read(ended, &byte, 1) < 0 && errno == EINTR) {
    }
    remove_tree(base);
    _exit(0);
}

bool place_open(void) {
    struct statfs about;
    int alive[2];
    if (statfs("/dev/shm", &about) != 0 || about.f_type != TMPFS_MAGIC) {
        fprintf(stderr, "bench: /dev/shm is not a file system in memory\n");
        return false;
    }
    if (pipe(alive) != 0) {
        return false;
    }
    if (mkdtemp(base) == NULL) {
        fprintf(stderr, "bench: %s: %s\n", base, strerror(errno));
        return false;
    }
    snprintf(place, sizeof place, "%s/turn", base);
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        close(alive[1]);
        wait_and_remove(alive[0]);
    }
    close(alive[0]);
    if (pid < 0) {
        remove_tree(base);
        return false;
    }
    return true;
}

const char *place_make(void) {
    return mkdir(place, 0700) == 0 ? place : NULL;
}

void place_clear(void) {
    remove_tree(place);
}
