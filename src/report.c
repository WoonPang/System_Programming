#include "fic.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct cursor {
    size_t base;
    size_t now;
};

static int different(const struct entry *a, const struct entry *b)
{
    return a->size != b->size || a->mtime_sec != b->mtime_sec ||
           a->mtime_nsec != b->mtime_nsec || a->crc != b->crc;
}

/* Both lists have already been sorted by their validated relative paths. */
static const char *next_change(const struct report *report, struct cursor *cursor,
                               enum change *type)
{
    const struct entries *base = report->baseline;
    const struct entries *now = report->current;
    while (cursor->base < base->count || cursor->now < now->count) {
        const struct entry *a = cursor->base < base->count ?
                                &base->items[cursor->base] : NULL;
        const struct entry *b = cursor->now < now->count ?
                                &now->items[cursor->now] : NULL;
        int order = !a ? 1 : !b ? -1 : strcmp(a->path, b->path);
        if (order > 0) {
            ++cursor->now;
            *type = ADDED;
            return b->path;
        }
        if (order < 0) {
            ++cursor->base;
            *type = DELETED;
            return a->path;
        }
        ++cursor->base;
        ++cursor->now;
        if (different(a, b)) {
            *type = MODIFIED;
            return b->path;
        }
    }
    return NULL;
}

int compare_entries(struct entries *base, struct entries *now, struct report *out)
{
    *out = (struct report){.baseline = base, .current = now};
    struct cursor cursor = {0};
    enum change type;
    while (!interrupted && next_change(out, &cursor, &type))
        ++out->counts[type];
    return interrupted ? FIC_CANCELLED : 0;
}

static int render_report(int fd, const struct report *report, int before_commit)
{
    const char *labels[] = {"ADDED ", "DELETED ", "MODIFIED "};
    struct cursor cursor = {0};
    enum change type;
    const char *path;
    while ((path = next_change(report, &cursor, &type))) {
        if (before_commit && interrupted)
            return FIC_CANCELLED;
        if (write_all(fd, labels[type], strlen(labels[type])) < 0 ||
            write_escaped(fd, path) < 0 || write_all(fd, "\n", 1) < 0)
            return FIC_ERROR;
    }
    char summary[120];
    int len = snprintf(summary, sizeof summary, "SUMMARY added=%zu deleted=%zu modified=%zu\n",
                       report->counts[ADDED], report->counts[DELETED], report->counts[MODIFIED]);
    if (len < 0 || (size_t)len >= sizeof summary) {
        errno = EOVERFLOW;
        return FIC_ERROR;
    }
    return write_all(fd, summary, (size_t)len);
}

static int write_report(int fd, const void *report)
{
    return render_report(fd, report, 1);
}

int publish_report(const char *state, const struct report *report)
{
    char *path = join_path(state, "report.log");
    if (!path) {
        path_error(state, errno);
        return FIC_ERROR;
    }
    int status = commit_file(path, write_report, report);
    free(path);
    if (status == 0 && render_report(STDOUT_FILENO, report, 0) < 0) {
        path_error("stdout", errno);
        return FIC_ERROR;
    }
    return status;
}
