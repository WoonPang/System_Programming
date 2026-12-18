#include "fic.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t crc_table[256];

static void prepare_crc_table(void)
{
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t value = i;
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1) ? UINT32_C(0xedb88320) : 0);
        crc_table[i] = value;
    }
}

static int same_time(struct timespec a, struct timespec b)
{
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int unchanged(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
           a->st_mode == b->st_mode && a->st_size == b->st_size &&
           same_time(FIC_MTIME(*a), FIC_MTIME(*b)) &&
           same_time(FIC_CTIME(*a), FIC_CTIME(*b));
}

static int verify_stat(int fd, const struct stat *expected)
{
    struct stat actual;
    if (fstat(fd, &actual) < 0)
        return -1;
    if (!unchanged(expected, &actual)) {
        errno = ESTALE;
        return -1;
    }
    return 0;
}

static int checksum_file(int fd, const struct stat *expected, struct entry *out)
{
    if (verify_stat(fd, expected) < 0)
        return -1;

    unsigned char buffer[65536];
    uint32_t crc = UINT32_MAX;
    uintmax_t total = 0;
    for (;;) {
        ssize_t count = read(fd, buffer, sizeof buffer);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (!count)
            break;
        total += (size_t)count;
        if (total > (uintmax_t)expected->st_size) {
            errno = ESTALE;
            return -1;
        }
        for (ssize_t i = 0; i < count; ++i)
            crc = (crc >> 8) ^ crc_table[(crc ^ buffer[i]) & 0xff];
    }
    if (total != (uintmax_t)expected->st_size) {
        errno = ESTALE;
        return -1;
    }
    if (verify_stat(fd, expected) < 0)
        return -1;

    out->size = total;
    out->mtime_sec = (intmax_t)FIC_MTIME(*expected).tv_sec;
    out->mtime_nsec = FIC_MTIME(*expected).tv_nsec;
    out->crc = crc ^ UINT32_MAX;
    return 0;
}

static int scan_directory(int fd, const char *prefix, int pipe_fd);

static int scan_item(int parent, const char *name, char *path, int pipe_fd)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
        path_error(path, errno);
        return -1;
    }
    int directory = S_ISDIR(st.st_mode);
    if (!directory && !S_ISREG(st.st_mode))
        return 0;

    int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK;
    int fd = openat(parent, name, directory ? flags | O_DIRECTORY : flags);
    if (fd < 0) {
        path_error(path, errno);
        return -1;
    }
    if (directory) {
        if (verify_stat(fd, &st) < 0) {
            path_error(path, errno);
            close(fd);
            return -1;
        }
        return scan_directory(fd, path, pipe_fd);
    }
    struct entry entry = {.path = path};
    int status = checksum_file(fd, &st, &entry);
    int saved = errno;
    if (close(fd) < 0 && status == 0) {
        status = -1;
        saved = errno;
    }
    if (status == 0) {
        status = write_entry(pipe_fd, &entry);
        saved = errno;
    }
    if (status < 0)
        path_error(path, saved);
    return status;
}

/* Takes ownership of fd, including when fdopendir fails. */
static int scan_directory(int fd, const char *prefix, int pipe_fd)
{
    const char *display = *prefix ? prefix : ".";
    struct stat before;
    if (fstat(fd, &before) < 0) {
        path_error(display, errno);
        close(fd);
        return -1;
    }
    DIR *dir = fdopendir(fd);
    if (!dir) {
        path_error(display, errno);
        close(fd);
        return -1;
    }

    int status = 0;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(dir);
        if (!item) {
            if (errno == EINTR)
                continue;
            if (errno || verify_stat(dirfd(dir), &before) < 0) {
                path_error(display, errno);
                status = -1;
            }
            break;
        }
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, ".."))
            continue;
        char *path = join_path(prefix, item->d_name);
        if (!path) {
            path_error(display, errno);
            status = -1;
            break;
        }
        status = scan_item(dirfd(dir), item->d_name, path, pipe_fd);
        free(path);
        if (status < 0)
            break;
    }
    if (closedir(dir) < 0 && status == 0) {
        path_error(display, errno);
        return -1;
    }
    return status;
}

int scan_tree(const char *root, int pipe_fd)
{
    int fd = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) {
        path_error(root, errno);
        return -1;
    }
    prepare_crc_table();
    return scan_directory(fd, "", pipe_fd);
}
