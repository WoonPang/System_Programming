#include "fic.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int require_new_baseline(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0)
        errno = EEXIST;
    else if (errno == ENOENT)
        return 0;
    path_error(path, errno);
    return FIC_ERROR;
}

static int next_line(FILE *file, char **line, size_t *capacity)
{
    ssize_t count;
    do {
        if (interrupted)
            return FIC_CANCELLED;
        errno = 0;
        count = getline(line, capacity, file);
        if (count >= 0 || errno != EINTR)
            break;
        clearerr(file);
    } while (!interrupted);
    if (interrupted)
        return FIC_CANCELLED;
    if (count < 0) {
        if (feof(file) && !ferror(file))
            return 0;
        if (!errno)
            errno = EIO;
        return FIC_ERROR;
    }
    if ((*line)[count - 1] != '\n' || memchr(*line, '\0', (size_t)count)) {
        errno = EINVAL;
        return FIC_ERROR;
    }
    (*line)[count - 1] = '\0';
    return 1;
}

static int read_baseline(FILE *file, const char *root, struct entries *out)
{
    char *line = NULL;
    size_t capacity = 0;
    int status = next_line(file, &line, &capacity);
    if (status == 0 || (status == 1 && strncmp(line, "FIC1\t", 5))) {
        errno = EINVAL;
        status = FIC_ERROR;
    }
    if (status == 1) {
        char *stored_root = hex_decode(line + 5);
        if (!stored_root)
            status = FIC_ERROR;
        else if (strcmp(stored_root, root)) {
            errno = EXDEV;
            status = FIC_ERROR;
        }
        free(stored_root);
    }
    if (status == 1) {
        while ((status = next_line(file, &line, &capacity)) == 1) {
            if (append_record(out, line) < 0) {
                status = FIC_ERROR;
                break;
            }
        }
    }
    free(line);
    return status == 0 ? sort_entries(out) : status;
}

int load_baseline(const char *path, const char *root, struct entries *out)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        path_error(path, errno);
        return FIC_ERROR;
    }
    struct stat st;
    int error = 0;
    if (fstat(fd, &st) < 0)
        error = errno;
    else if (!S_ISREG(st.st_mode))
        error = EINVAL;
    FILE *file = error ? NULL : fdopen(fd, "r");
    if (!file) {
        path_error(path, error ? error : errno);
        close(fd);
        return FIC_ERROR;
    }
    int status = read_baseline(file, root, out);
    int saved = errno;
    if (fclose(file) < 0 && status == 0) {
        status = FIC_ERROR;
        saved = errno;
    }
    if (status == FIC_ERROR) {
        if (saved == EXDEV) {
            const char msg[] = "ERROR baseline root does not match target directory\n";
            (void)write_all(STDERR_FILENO, msg, sizeof msg - 1);
        } else {
            path_error(path, saved);
        }
    }
    return status;
}

struct baseline_contents {
    const char *root;
    const struct entries *entries;
};

static int write_baseline(int fd, const void *data)
{
    const struct baseline_contents *baseline = data;
    char *hex = hex_encode(baseline->root);
    if (!hex)
        return FIC_ERROR;
    int ok = write_all(fd, "FIC1\t", 5) == 0 &&
             write_all(fd, hex, strlen(hex)) == 0 &&
             write_all(fd, "\n", 1) == 0;
    free(hex);
    if (!ok)
        return FIC_ERROR;
    for (size_t i = 0; i < baseline->entries->count; ++i) {
        if (interrupted)
            return FIC_CANCELLED;
        if (write_entry(fd, &baseline->entries->items[i]) < 0)
            return FIC_ERROR;
    }
    return 0;
}

int save_baseline(const struct options *opt, const struct entries *items)
{
    char *path = join_path(opt->state, "baseline.tsv");
    if (!path) {
        path_error(opt->state, errno);
        return FIC_ERROR;
    }
    const struct baseline_contents baseline = {opt->root, items};
    int status = require_new_baseline(path);
    if (status == 0)
        status = commit_file(path, write_baseline, &baseline);
    free(path);
    return status;
}
