#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <getopt.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "kept.h"
#include "place.h"
#include "turns.h"

enum {
    PATH_SIZE = 4096,
    MOST_ENTRIES = 256,
    LONG_RUN_MS = 1000,
};

typedef struct options {
    uint32_t rounds;
    uint32_t long_rounds;
    turn_limits limits;
    const char *only;
    const char *without;
    const char *list;
    const char *class;
    FILE *output;
    bool again;
} options;

typedef struct selection {
    bench_entry entries[MOST_ENTRIES];
    size_t count;
} selection;

/* One entry on one picture while its rounds run. */
typedef struct run {
    const bench_entry *entry;
    turn_sample samples[TURNS_MOST_ROUNDS]; /* one for each round, or the one that ended the run */
    uint32_t rounds;
    uint32_t wanted;
    turn_status status;
    bool kept;
} run;

/* What became of the pictures of a bench. */
typedef struct tally {
    size_t pictures;
    size_t missing; /* pictures without a line for each entry, and lists that could not be read */
    bool ok;
} tally;

typedef struct spread {
    double middle, low, high;
} spread;

static char cache[PATH_SIZE - 64];

static uint64_t hash_bytes(const uint8_t *bytes, size_t size, uint64_t seed) {
    uint64_t hash = UINT64_C(14695981039346656037) ^ seed;
    for (size_t i = 0; i < size; ++i) {
        hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t hash_picture(const bench_picture *picture) {
    return hash_bytes(picture->pixels, picture->size, (uint64_t)picture->width << 32 | picture->height);
}

static bool matches(const char *patterns, const bench_entry *entry) {
    char name[128];
    char *rest = NULL;
    char *copy = strdup(patterns);
    bool found = false;
    if (copy == NULL) {
        fprintf(stderr, "bench: out of memory\n");
        exit(1);
    }
    snprintf(name, sizeof name, "%s@%u", entry->name, entry->threads);
    for (char *one = strtok_r(copy, ",", &rest); one != NULL && !found; one = strtok_r(NULL, ",", &rest)) {
        found = fnmatch(one, name, 0) == 0 || fnmatch(one, entry->name, 0) == 0;
    }
    free(copy);
    return found;
}

static bool is_wanted(const options *opts, const bench_entry *entry) {
    return (opts->only == NULL || matches(opts->only, entry)) &&
           !(opts->without != NULL && matches(opts->without, entry));
}

static void add_entry(selection *chosen, const bench_entry *entry) {
    if (chosen->count == MOST_ENTRIES) {
        fprintf(stderr, "bench: more than %d entries\n", MOST_ENTRIES);
        exit(2);
    }
    chosen->entries[chosen->count++] = *entry;
}

static int compare_doubles(const void *a, const void *b) {
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

static double quantile(const double *sorted, uint32_t count, double at) {
    double place = at * (double)(count - 1);
    uint32_t below = (uint32_t)place;
    uint32_t above = below + 1 < count ? below + 1 : below;
    return sorted[below] + (sorted[above] - sorted[below]) * (place - (double)below);
}

static spread spread_of(const run *r, size_t offset) {
    double values[TURNS_MOST_ROUNDS];
    if (r->rounds == 0) {
        return (spread){0};
    }
    for (uint32_t i = 0; i < r->rounds; ++i) {
        memcpy(&values[i], (const unsigned char *)&r->samples[i] + offset, sizeof values[i]);
    }
    qsort(values, r->rounds, sizeof *values, compare_doubles);
    return (spread){
        .middle = quantile(values, r->rounds, 0.5),
        .low = quantile(values, r->rounds, 0.25),
        .high = quantile(values, r->rounds, 0.75),
    };
}

static const size_t measures[] = {
    offsetof(turn_sample, write.wall),
    offsetof(turn_sample, write.cpu),
    offsetof(turn_sample, read.wall),
    offsetof(turn_sample, read.cpu),
};

static void print_header(FILE *out) {
    fputs("picture\tclass\twidth\theight\tchannels\thash\tcodec\tversion\trevision\tthreads\twrite_threads\tread_"
          "threads\treader"
          "\tstatus\trounds\tkept\tbytes",
          out);
    const char *const names[] = {"write", "write_cpu", "read", "read_cpu"};
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        fprintf(out, "\t%s\t%s_q1\t%s_q3", names[i], names[i], names[i]);
    }
    fputs("\tload\n", out);
}

static void print_run(FILE *out, const char *name, const char *class, const bench_picture *picture, uint64_t hash,
                      const run *r) {
    const bench_entry *entry = r->entry;
    const bench_codec *codec = entry->codec;
    fprintf(out, "%s\t%s\t%u\t%u\t%u\t%016" PRIx64, name, class, picture->width, picture->height, picture->channels,
            hash);
    fprintf(out, "\t%s\t%s\t%u\t%u\t%u\t%u\t%s", entry->name, bench_version(entry), codec->revision, entry->threads,
            bench_at_most(entry->threads, codec->write_most), bench_at_most(entry->threads, codec->read_most),
            bench_reader(entry));
    fprintf(out, "\t%s\t%u\t%d\t%" PRIu64, turn_status_name(r->status), r->rounds, r->kept,
            r->rounds > 0 ? r->samples[0].bytes : 0);
    for (size_t i = 0; i < sizeof measures / sizeof *measures; ++i) {
        spread s = spread_of(r, measures[i]);
        fprintf(out, "\t%.6f\t%.6f\t%.6f", s.middle, s.low, s.high);
    }
    double load = r->rounds > 0 ? spread_of(r, offsetof(turn_sample, load)).middle : r->samples[0].load;
    fprintf(out, "\t%.2f\n", load);
}

/* A slow entry runs once, without a warm-up, and its result is kept. */
static void run_slow(run *r, const bench_picture *picture, uint64_t hash, const options *opts) {
    char path[PATH_SIZE];
    turn_sample sample;
    snprintf(path, sizeof path, "%s/kept.tsv", cache);
    r->kept = !opts->again && kept_find(path, r->entry, hash, &opts->limits, &sample);
    if (!r->kept) {
        sample = turn_take(r->entry, picture, &opts->limits);
        if (sample.status != TURN_UNSUPPORTED && !kept_add(path, r->entry, hash, &opts->limits, &sample)) {
            fprintf(stderr, "bench: cannot keep a result in %s\n", path);
        }
    }
    r->status = sample.status;
    r->samples[0] = sample;
    r->rounds = sample.status == TURN_OK ? 1 : 0;
}

static void warm_up(run *r, const bench_picture *picture, const options *opts) {
    turn_sample sample = turn_take(r->entry, picture, &opts->limits);
    r->status = sample.status;
    r->samples[0] = sample;
    r->wanted = sample.write.wall + sample.read.wall > LONG_RUN_MS ? opts->long_rounds : opts->rounds;
}

static void take_turn(run *r, const bench_picture *picture, const options *opts) {
    turn_sample sample = turn_take(r->entry, picture, &opts->limits);
    if (sample.status == TURN_OK) {
        r->samples[r->rounds++] = sample;
    } else {
        r->status = sample.status;
        r->samples[0] = sample;
        r->rounds = 0;
    }
}

/* The entries that still need rounds, in the order of the table. */
static size_t find_live(run *runs, size_t count, run **live) {
    size_t found = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!runs[i].entry->slow && runs[i].status == TURN_OK && runs[i].rounds < runs[i].wanted) {
            live[found++] = &runs[i];
        }
    }
    return found;
}

static void run_rounds(run *runs, size_t count, const bench_picture *picture, const options *opts) {
    run *live[MOST_ENTRIES];
    uint32_t most = opts->rounds > opts->long_rounds ? opts->rounds : opts->long_rounds;
    for (uint32_t round = 0; round < most; ++round) {
        size_t left = find_live(runs, count, live);
        for (size_t place = 0; place < left; ++place) {
            take_turn(live[turn_order(round, most, left, place)], picture, opts);
        }
    }
}

static bool is_no_mistake(turn_status status) {
    return status == TURN_OK || status == TURN_UNSUPPORTED || status == TURN_TOO_SLOW;
}

/* The results are lines with fields between tabs, and a line that begins with # is a comment. */
static bool is_plain(const char *text) {
    for (const char *c = text; *c != '\0'; ++c) {
        if (iscntrl((unsigned char)*c)) {
            return false;
        }
    }
    return text[0] != '#';
}

static bool bench_picture_file(const char *path, const char *class, const selection *chosen, const options *opts,
                               size_t *missing) {
    char why[BENCH_WHY_SIZE];
    bench_picture picture;
    *missing += 1; /* until its results are written */
    const char *slash = strrchr(path, '/');
    const char *name = slash != NULL ? slash + 1 : path;
    if (!is_plain(name) || !is_plain(class)) {
        fprintf(stderr, "bench: %s: a picture or class whose name begins with # or holds a control character\n", path);
        return false;
    }
    if (!bench_picture_load(path, &picture, why)) {
        fprintf(stderr, "bench: %s: %s\n", path, why);
        return false;
    }
    run *runs = calloc(chosen->count, sizeof *runs);
    if (runs == NULL) {
        bench_picture_free(&picture);
        return false;
    }
    uint64_t hash = hash_picture(&picture);
    fprintf(stderr, "%s: load %.2f\n", name, turn_load());
    for (size_t i = 0; i < chosen->count; ++i) {
        runs[i].entry = &chosen->entries[i];
        if (runs[i].entry->slow) {
            run_slow(&runs[i], &picture, hash, opts);
        } else {
            warm_up(&runs[i], &picture, opts);
        }
    }
    run_rounds(runs, chosen->count, &picture, opts);
    bool ok = true;
    for (size_t i = 0; i < chosen->count; ++i) {
        print_run(opts->output, name, class, &picture, hash, &runs[i]);
        ok = is_no_mistake(runs[i].status) && ok;
    }
    *missing -= 1;
    fflush(opts->output);
    free(runs);
    bench_picture_free(&picture);
    return ok;
}

static void bench_file(const char *path, const char *class, const selection *chosen, const options *opts,
                       tally *total) {
    total->pictures += 1;
    total->ok = bench_picture_file(path, class, chosen, opts, &total->missing) && total->ok;
}

/* The class is what the name of the file says before the first dash or dot. */
static void bench_named(const char *path, const selection *chosen, const options *opts, tally *total) {
    char class[64];
    const char *slash = strrchr(path, '/');
    snprintf(class, sizeof class, "%s", slash != NULL ? slash + 1 : path);
    class[strcspn(class, "-.")] = '\0';
    bench_file(path, opts->class != NULL ? opts->class : class, chosen, opts, total);
}

/* Each line of a list holds a path and perhaps a tab and the class. */
static void bench_list(const selection *chosen, const options *opts, tally *total) {
    char line[PATH_SIZE];
    FILE *file = fopen(opts->list, "r");
    if (file == NULL) {
        fprintf(stderr, "bench: %s: %s\n", opts->list, strerror(errno));
        total->missing += 1;
        total->ok = false;
        return;
    }
    size_t before = total->pictures;
    while (fgets(line, sizeof line, file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (tab != NULL) {
            *tab = '\0';
            bench_file(line, tab + 1, chosen, opts, total);
        } else if (line[0] != '\0') {
            bench_named(line, chosen, opts, total);
        }
    }
    if (ferror(file)) {
        fprintf(stderr, "bench: %s: %s\n", opts->list, strerror(errno));
        total->missing += 1;
        total->ok = false;
    } else if (total->pictures == before) {
        fprintf(stderr, "bench: %s: the list names no picture\n", opts->list);
        total->missing += 1;
        total->ok = false;
    }
    fclose(file);
}

static void print_moment(FILE *out, const char *what) {
    char text[32];
    time_t now = time(NULL);
    struct tm parts;
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", localtime_r(&now, &parts));
    fprintf(out, "# %s %s load %.2f processors %d\n", what, text, turn_load(), get_nprocs());
}

/* A script may hold the lock around several benches. Its open file is inherited, perhaps beside others of the same file
 * that hold nothing, and only locking the one that holds it succeeds. */
static bool lock_inherited(int own) {
    struct stat wanted;
    DIR *open_files = opendir("/proc/self/fd");
    if (open_files == NULL || fstat(own, &wanted) != 0) {
        if (open_files != NULL) {
            closedir(open_files);
        }
        return false;
    }
    bool locked = false;
    for (struct dirent *one; !locked && (one = readdir(open_files)) != NULL;) {
        struct stat found;
        char *end;
        long fd = strtol(one->d_name, &end, 10);
        if (end == one->d_name || *end != '\0' || fd == own || fstat((int)fd, &found) != 0) {
            continue;
        }
        locked =
            found.st_dev == wanted.st_dev && found.st_ino == wanted.st_ino && flock((int)fd, LOCK_EX | LOCK_NB) == 0;
    }
    closedir(open_files);
    return locked;
}

static bool lock_machine(void) {
    char path[PATH_SIZE];
    snprintf(path, sizeof path, "%s/bench.lock", cache);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "bench: %s: %s\n", path, strerror(errno));
        return false;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) == 0 || lock_inherited(fd)) {
        return true;
    }
    fprintf(stderr, "bench: another bench runs, waiting for it\n");
    return flock(fd, LOCK_EX) == 0;
}

static bool find_cache(void) {
    const char *base = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int length = base != NULL && base[0] == '/' ? snprintf(cache, sizeof cache, "%s/titellus", base)
                                                : snprintf(cache, sizeof cache, "%s/.cache/titellus", home);
    return length > 0 && (size_t)length < sizeof cache;
}

/*
 * A library is copied when the bench starts, and every turn loads that copy, so a build that replaces the file in the
 * meantime changes nothing. Its hash stands for the version.
 */
static bool copy_library(const char *path, bench_entry *entry) {
    char why[BENCH_WHY_SIZE];
    uint8_t *bytes = NULL;
    size_t size = 0;
    char *version = malloc(17);
    char *copy = malloc(64);
    if (version == NULL || copy == NULL || !bench_file_load(path, &bytes, &size, why)) {
        fprintf(stderr, "bench: %s: %s\n", path, copy != NULL && version != NULL ? why : "out of memory");
        return false;
    }
    snprintf(version, 17, "%016" PRIx64, hash_bytes(bytes, size, 0));
    int fd = memfd_create("library", MFD_CLOEXEC);
    for (size_t done = 0; fd >= 0 && done < size;) {
        ssize_t wrote = write(fd, bytes + done, size - done);
        if (wrote <= 0) {
            close(fd);
            fd = -1;
        } else {
            done += (size_t)wrote;
        }
    }
    free(bytes);
    if (fd < 0) {
        fprintf(stderr, "bench: %s: cannot copy it: %s\n", path, strerror(errno));
        return false;
    }
    snprintf(copy, 64, "/proc/self/fd/%d", fd);
    entry->version = version;
    entry->context = copy;
    return true;
}

static void add_library(selection *libraries, const char *text) {
    char *name = strdup(text);
    char *equals = name != NULL ? strchr(name, '=') : NULL;
    if (equals == NULL) {
        fprintf(stderr, "bench: a library is given as name=path\n");
        exit(2);
    }
    *equals = '\0';
    bench_entry entry = {.name = name, .codec = &bench_library_codec};
    if (!copy_library(equals + 1, &entry)) {
        exit(2);
    }
    for (uint32_t threads = 1; threads <= 8; threads *= 8) {
        entry.threads = threads;
        add_entry(libraries, &entry);
    }
}

static _Noreturn void usage(void) {
    fputs("usage: bench [options] picture.raw...\n"
          "  -o, --output FILE     write the results there and not to standard output\n"
          "  -l, --list FILE       pictures from a file, one on each line, with a tab and the class after it\n"
          "  -c, --class NAME      class of the pictures on the command line\n"
          "  -e, --only NAMES      only these entries: name or name@threads, with * and ?, separated by commas\n"
          "  -x, --without NAMES   not these entries\n"
          "  -L, --library N=PATH  a shared library with bench_write and bench_read, may be given again\n"
          "  -r, --rounds N        rounds for each entry (9)\n"
          "  -R, --long-rounds N   rounds for an entry that takes over a second (3)\n"
          "  -t, --limit SECONDS   time limit for a write and a read together (30)\n"
          "  -m, --memory GB       memory that each entry may hold (8)\n"
          "  -a, --again           run the slow entries even when their results are kept\n"
          "  -n, --names           print the entries and stop\n",
          stderr);
    exit(2);
}

static uint32_t rounds_or_usage(const char *text) {
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (value < 1 || value > TURNS_MOST_ROUNDS || *end != '\0') {
        usage();
    }
    return (uint32_t)value;
}

static uint64_t gigabytes_or_usage(const char *text) {
    char *end = NULL;
    double value = strtod(text, &end);
    if (!(value > 0 && value <= 1e6) || *end != '\0') {
        usage();
    }
    return (uint64_t)(value * 1e9);
}

static bool parse(int argc, char **argv, options *opts, selection *libraries) {
    static const struct option longs[] = {
        {"output", required_argument, NULL, 'o'},  {"list", required_argument, NULL, 'l'},
        {"class", required_argument, NULL, 'c'},   {"only", required_argument, NULL, 'e'},
        {"without", required_argument, NULL, 'x'}, {"library", required_argument, NULL, 'L'},
        {"rounds", required_argument, NULL, 'r'},  {"long-rounds", required_argument, NULL, 'R'},
        {"limit", required_argument, NULL, 't'},   {"memory", required_argument, NULL, 'm'},
        {"again", no_argument, NULL, 'a'},         {"names", no_argument, NULL, 'n'},
        {"help", no_argument, NULL, 'h'},          {0},
    };
    bool names = false;
    int option = 0;
    while ((option = getopt_long(argc, argv, "o:l:c:e:x:L:r:R:t:m:an", longs, NULL)) != -1) {
        switch (option) {
        case 'o':
            opts->output = fopen(optarg, "w");
            if (opts->output == NULL) {
                fprintf(stderr, "bench: %s: %s\n", optarg, strerror(errno));
                exit(2);
            }
            break;
        case 'l':
            opts->list = optarg;
            break;
        case 'c':
            opts->class = optarg;
            break;
        case 'e':
            opts->only = optarg;
            break;
        case 'x':
            opts->without = optarg;
            break;
        case 'L':
            add_library(libraries, optarg);
            break;
        case 'r':
            opts->rounds = rounds_or_usage(optarg);
            break;
        case 'R':
            opts->long_rounds = rounds_or_usage(optarg);
            break;
        case 't':
            opts->limits.seconds = strtod(optarg, NULL);
            break;
        case 'm':
            opts->limits.memory = gigabytes_or_usage(optarg);
            break;
        case 'a':
            opts->again = true;
            break;
        case 'n':
            names = true;
            break;
        default:
            usage();
        }
    }
    if (!(opts->limits.seconds > 0 && opts->limits.seconds <= 86400) ||
        (!names && optind == argc && opts->list == NULL)) {
        usage();
    }
    return names;
}

static void print_names(const selection *chosen) {
    for (size_t i = 0; i < chosen->count; ++i) {
        const bench_entry *entry = &chosen->entries[i];
        printf("%s@%u\t%s%s\n", entry->name, entry->threads, bench_version(entry), entry->slow ? "\tslow" : "");
    }
}

/* Results that did not reach their file are no results. */
static bool finish_output(FILE *output) {
    bool ok = fflush(output) == 0 && !ferror(output);
    if (fclose(output) != 0 || !ok) {
        fprintf(stderr, "bench: cannot write the results: %s\n", strerror(errno));
        return false;
    }
    return true;
}

int main(int argc, char **argv) {
    static selection chosen;
    static selection libraries;
    options opts = {
        .rounds = 9,
        .long_rounds = 3,
        .limits = {.seconds = 30, .memory = UINT64_C(8000000000)},
        .output = stdout,
    };
    bool names = parse(argc, argv, &opts, &libraries);
    for (size_t i = 0; i < libraries.count; ++i) {
        add_entry(&chosen, &libraries.entries[i]);
    }
    for (size_t i = 0; i < bench_table_count; ++i) {
        if (is_wanted(&opts, &bench_table[i])) {
            add_entry(&chosen, &bench_table[i]);
        }
    }
    if (chosen.count == 0) {
        fprintf(stderr, "bench: no entry has such a name, --names prints them\n");
        return 2;
    }
    if (names) {
        print_names(&chosen);
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    if (!find_cache() || !place_open() || !lock_machine()) {
        return 1;
    }
    print_moment(opts.output, "start");
    print_header(opts.output);
    tally total = {.ok = true};
    if (opts.list != NULL) {
        bench_list(&chosen, &opts, &total);
    }
    for (int i = optind; i < argc; ++i) {
        bench_named(argv[i], &chosen, &opts, &total);
    }
    if (total.missing > 0) {
        fprintf(opts.output, "# missing %zu of the pictures or lists asked for\n", total.missing);
    }
    print_moment(opts.output, "end");
    return finish_output(opts.output) && total.ok ? 0 : 1;
}
