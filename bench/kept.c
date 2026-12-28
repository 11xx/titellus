#include "kept.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum {
    LINE_SIZE = 1024,
    KEY_SIZE = 512,
};

static bool make_key(char *key, const bench_entry *entry, uint64_t picture_hash, const turn_limits *limits) {
    int length =
        snprintf(key, KEY_SIZE, "%s\t%s\t%u\t%s\t%u\t%" PRIu64 "\t%016" PRIx64 "\t", entry->name, bench_version(entry),
                 entry->codec->revision, bench_reader(entry), entry->threads, limits->memory, picture_hash);
    return length > 0 && length < KEY_SIZE;
}

static bool counts(const turn_sample *kept, double kept_limit, double limit) {
    return kept->status == TURN_TOO_SLOW ? kept_limit >= limit
                                         : kept->status == TURN_OK && kept->write.wall + kept->read.wall <= limit * 1e3;
}

bool kept_find(const char *path, const bench_entry *entry, uint64_t picture_hash, const turn_limits *limits,
               turn_sample *out) {
    char key[KEY_SIZE];
    char line[LINE_SIZE];
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return false;
    }
    bool found = false;
    if (make_key(key, entry, picture_hash, limits)) {
        size_t length = strlen(key);
        while (fgets(line, sizeof line, file) != NULL) {
            unsigned status = 0;
            double kept_limit = 0;
            turn_sample got = {0};
            if (strncmp(line, key, length) != 0 ||
                sscanf(line + length, "%u\t%lf\t%" SCNu64 "\t%lf\t%lf\t%lf\t%lf\t%lf", &status, &kept_limit, &got.bytes,
                       &got.write.wall, &got.write.cpu, &got.read.wall, &got.read.cpu, &got.load) != 8) {
                continue;
            }
            got.status = (turn_status)status;
            if (counts(&got, kept_limit, limits->seconds)) {
                *out = got;
                found = true;
            } else if (got.status != TURN_OK && got.status != TURN_TOO_SLOW) {
                found = false; /* a later failure takes back what came before */
            }
        }
    }
    fclose(file);
    return found;
}

bool kept_add(const char *path, const bench_entry *entry, uint64_t picture_hash, const turn_limits *limits,
              const turn_sample *sample) {
    char key[KEY_SIZE];
    if (!make_key(key, entry, picture_hash, limits)) {
        return false;
    }
    FILE *file = fopen(path, "a");
    if (file == NULL) {
        return false;
    }
    bool ok = fprintf(file, "%s%u\t%.17g\t%" PRIu64 "\t%.6f\t%.6f\t%.6f\t%.6f\t%.2f\n", key, (unsigned)sample->status,
                      limits->seconds, sample->bytes, sample->write.wall, sample->write.cpu, sample->read.wall,
                      sample->read.cpu, sample->load) > 0;
    return fclose(file) == 0 && ok;
}
