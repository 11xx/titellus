#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * A library for the checks of the bench, which copies pixels and misbehaves as the variable ODD says. It notes every
 * write in the file ODD_LOG, so it knows how many came before.
 */
int bench_write(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t channels, uint32_t threads,
                uint8_t **out, size_t *out_len);
int bench_read(const uint8_t *data, size_t len, uint32_t threads, uint8_t **pixels, uint32_t *width, uint32_t *height,
               uint32_t *channels);

static int is_odd(const char *what) {
    const char *odd = getenv("ODD");
    return odd != NULL && strcmp(odd, what) == 0;
}

static void wait_ms(long ms) {
    nanosleep(&(struct timespec){.tv_sec = ms / 1000, .tv_nsec = ms % 1000 * 1000000}, NULL);
}

static long note(uint32_t threads) {
    FILE *log = fopen(getenv("ODD_LOG"), "a");
    if (log == NULL) {
        return 0;
    }
    fseek(log, 0, SEEK_END);
    long before = ftell(log);
    fprintf(log, "%u\n", threads);
    fclose(log);
    return before / 2;
}

__attribute__((constructor)) static void start(void) {
    if (is_odd("slow-loading")) {
        wait_ms(300);
    }
}

int bench_write(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t channels, uint32_t threads,
                uint8_t **out, size_t *out_len) {
    const uint32_t head[] = {width, height, channels, (uint32_t)note(threads)};
    size_t size = (size_t)width * height * channels;
    if (is_odd("slow-writing")) {
        wait_ms(60);
    }
    if (is_odd("long-writing")) {
        wait_ms(1100);
    }
    if (is_odd("files")) {
        FILE *left = fopen("left-behind", "wb");
        fclose(left);
        fclose(fopen(strcat(strcpy((char[4096]){0}, getenv("XDG_CACHE_HOME")), "/spill"), "wb"));
        wait_ms(60000);
    }
    if (is_odd("changes-input")) {
        ((uint8_t *)(uintptr_t)pixels)[0] ^= 1U;
    }
    *out = malloc(sizeof head + size);
    memcpy(*out, head, sizeof head);
    memcpy(*out + sizeof head, pixels, size);
    *out_len = sizeof head + size;
    return 0;
}

/* The first run of each entry is right. Only a comparison after every run finds what goes wrong later. */
int bench_read(const uint8_t *data, size_t len, uint32_t threads, uint8_t **pixels, uint32_t *width, uint32_t *height,
               uint32_t *channels) {
    uint32_t head[4];
    (void)threads;
    memcpy(head, data, sizeof head);
    *pixels = malloc(len - sizeof head);
    memcpy(*pixels, data + sizeof head, len - sizeof head);
    *width = head[0];
    *height = head[1];
    *channels = head[2];
    if (is_odd("wrong-later") && head[3] >= 2) {
        (*pixels)[0] ^= 1;
    }
    return 0;
}
