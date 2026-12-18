#ifndef FIC_H
#define FIC_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

enum command { INIT, CHECK };
struct options {
    enum command command;
    char *root;
    char *state;
};

struct entry {
    char *path;
    uintmax_t size;
    intmax_t mtime_sec;
    long mtime_nsec;
    uint32_t crc;
};

struct entries {
    struct entry *items;
    size_t count;
    size_t capacity;
};

enum change { ADDED, DELETED, MODIFIED, CHANGE_COUNT };
struct report {
    struct entries *baseline;
    struct entries *current;
    size_t counts[CHANGE_COUNT];
};

#define FIC_ERROR (-1)
#define FIC_CANCELLED (-2)

#ifdef __APPLE__
#define FIC_MTIME(st) ((st).st_mtimespec)
#define FIC_CTIME(st) ((st).st_ctimespec)
#else
#define FIC_MTIME(st) ((st).st_mtim)
#define FIC_CTIME(st) ((st).st_ctim)
#endif

extern volatile sig_atomic_t interrupted;

char *join_path(const char *parent, const char *name);
int write_all(int fd, const void *data, size_t len);
int write_escaped(int fd, const char *path);
void path_error(const char *path, int error);
char *hex_encode(const char *data);
char *hex_decode(const char *data);
int write_entry(int fd, const struct entry *entry);
int append_record(struct entries *entries, char *record);
int sort_entries(struct entries *entries);
void free_entries(struct entries *entries);

int parse_args(int argc, char **argv, struct options *out);
int acquire_lock(const char *state);
int require_new_baseline(const char *path);
int load_baseline(const char *path, const char *root, struct entries *out);
int save_baseline(const struct options *opt, const struct entries *items);
int commit_file(const char *path, int (*write_contents)(int, const void *),
                const void *data);
int scan_tree(const char *root, int pipe_fd);
int collect_scan(const char *root, int lock_fd, struct entries *out);
int compare_entries(struct entries *base, struct entries *now, struct report *out);
int publish_report(const char *state, const struct report *report);

#endif
