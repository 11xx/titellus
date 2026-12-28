#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../bench.h"

/*
 * Prints for every entry what its reader says about its file: whole, without the last byte, without the last twelve,
 * which are the final chunk of a PNG file, and with either checksum of a PNG file wrong. The number behind the first
 * answer is that of the channels. A reader may crash, so each call has a process of its own.
 */
enum {
    WIDTH = 97,
    HEIGHT = 61,
    REFUSED = 100,
    ABSENT = 101, /* the file has no such checksum */
};

typedef enum damage {
    WHOLE,
    LAST_BYTE,
    LAST_CHUNK,
    WRONG_CRC,
    WRONG_ADLER,
    DAMAGES,
} damage;

static uint32_t load_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static void store_be32(uint8_t *p, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) {
        p[i] = (uint8_t)(v >> (24U - 8U * i));
    }
}

static uint32_t crc_of(const uint8_t *p, size_t size) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = crc >> 1 ^ (crc & 1U ? UINT32_C(0xEDB88320) : 0);
        }
    }
    return ~crc;
}

/* The pixels end with the Adler-32 of their stream, and the chunk around them with its CRC. */
static bool break_checksum(bench_bytes *file, damage what) {
    uint8_t *last = NULL;
    if (file->size < 8 || memcmp(file->data + 1, "PNG", 3) != 0) {
        return false;
    }
    for (size_t at = 8; at + 12 <= file->size; at += load_be32(file->data + at) + 12) {
        if (memcmp(file->data + at + 4, "IDAT", 4) == 0 && load_be32(file->data + at) >= 4) {
            last = file->data + at;
        }
    }
    if (last == NULL) {
        return false;
    }
    size_t size = load_be32(last);
    uint8_t *crc = last + 8 + size;
    if (what == WRONG_CRC) {
        crc[3] ^= 1;
    } else {
        crc[-1] ^= 1;
        store_be32(crc, crc_of(last + 4, size + 4));
    }
    return true;
}

static int read_damaged(const bench_entry *entry, const bench_picture *picture, const char *directory, damage what) {
    static const size_t cuts[DAMAGES] = {[LAST_BYTE] = 1, [LAST_CHUNK] = 12};
    bench_task task = {.picture = picture, .directory = directory, .level = entry->level, .threads = 1};
    bench_bytes file = {0};
    bench_decoded got = {0};
    char why[BENCH_WHY_SIZE];
    if (entry->codec->write(&task, &file) != BENCH_OK || file.size <= cuts[what]) {
        return REFUSED;
    }
    /* A copy that ends where the file is cut, so a reader that goes on finds nothing useful there. */
    bench_bytes part = {.data = malloc(file.size - cuts[what]), .size = file.size - cuts[what], .owner = file.owner};
    memcpy(part.data, file.data, part.size);
    if ((what == WRONG_CRC || what == WRONG_ADLER) && !break_checksum(&part, what)) {
        return ABSENT;
    }
    bool right = entry->codec->read(&task, &part, &got) == BENCH_OK && got.width == WIDTH && got.height == HEIGHT &&
                 bench_picture_same(picture, got.pixels.data, got.channels, why);
    return right ? (int)got.channels : REFUSED;
}

static void try_reading(const bench_entry *entry, const bench_picture *picture, const char *directory, damage what) {
    int status = 0;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        _exit(read_damaged(entry, picture, directory, what));
    }
    waitpid(pid, &status, 0);
    int answer = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (answer < 0) {
        printf("\tcrashed");
    } else if (answer >= REFUSED) {
        printf(answer == ABSENT ? "\tabsent" : "\trefused");
    } else {
        printf("\tright %d", answer);
    }
}

int main(int argc, char **argv) {
    static uint8_t pixels[WIDTH * HEIGHT * 3];
    bench_picture picture = {.pixels = pixels, .size = sizeof pixels, .width = WIDTH, .height = HEIGHT, .channels = 3};
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof pixels; ++i) {
        pixels[i] = (uint8_t)(i / 3 % WIDTH * i / 700);
    }
    for (size_t i = 0; i < bench_table_count; ++i) {
        const bench_entry *entry = &bench_table[i];
        printf("%s@%u", entry->name, entry->threads);
        for (damage what = WHOLE; what < DAMAGES; ++what) {
            try_reading(entry, &picture, argv[1], what);
        }
        putchar('\n');
    }
    return 0;
}
