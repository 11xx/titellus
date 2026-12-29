#define _XOPEN_SOURCE 700

#include "out_file.h"

#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

static const char ending[] = ".XXXXXX"; /* mkstemp fills it in */

static void forget(out_file *out) {
    free(out->path);
    free(out->early);
    *out = (out_file){0};
}

/* The rights that a new file gets. */
static mode_t usual_mode(void) {
    const mode_t mask = umask(0);
    (void)umask(mask);
    return (S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH) & ~mask;
}

static bool open_beside(const char *path, mode_t mode, out_file *out) {
    const size_t length = strlen(path);
    out->path = malloc(length + 1U);
    out->early = malloc(length + sizeof ending);
    if (out->path == NULL || out->early == NULL) {
        return false;
    }
    memcpy(out->path, path, length + 1U);
    memcpy(out->early, path, length);
    memcpy(out->early + length, ending, sizeof ending);
    const int file = mkstemp(out->early);
    if (file < 0) {
        return false;
    }
    out->stream = (fchmod(file, mode) == 0) ? fdopen(file, "wb") : NULL;
    if (out->stream == NULL) {
        (void)close(file);
        (void)unlink(out->early);
    }
    return out->stream != NULL;
}

bool open_out(const char *path, out_file *out) {
    *out = (out_file){0};
    if (strcmp(path, "-") == 0) {
        out->stream = stdout;
        return true;
    }
    struct stat found;
    const bool is_there = stat(path, &found) == 0;
    if (is_there && !S_ISREG(found.st_mode)) {
        out->stream = fopen(path, "wb");
        return out->stream != NULL;
    }
    char *real = is_there ? realpath(path, NULL) : NULL; /* a link stays, and what it leads to is replaced */
    const bool ok = (!is_there || (real != NULL && access(real, W_OK) == 0)) &&
                    open_beside(is_there ? real : path, is_there ? found.st_mode & 0777U : usual_mode(), out);
    free(real);
    if (!ok) {
        forget(out);
    }
    return ok;
}

bool close_out(out_file *out, bool is_complete) {
    bool ok = is_complete && ferror(out->stream) == 0;
    ok = (fclose(out->stream) == 0) && ok;
    if (out->early != NULL) {
        ok = ok && rename(out->early, out->path) == 0;
        if (!ok) {
            (void)unlink(out->early);
        }
    }
    forget(out);
    return ok;
}
