#include "fic.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

int acquire_lock(const char *state)
{
    char *path = join_path(state, ".fic.lock");
    if (!path) {
        path_error(state, errno);
        return -1;
    }
    int fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) {
        path_error(path, errno);
        free(path);
        return -1;
    }
    struct stat st;
    int error = 0;
    if (fstat(fd, &st) < 0)
        error = errno;
    else if (!S_ISREG(st.st_mode))
        error = EINVAL;
    else if (flock(fd, LOCK_EX | LOCK_NB) < 0)
        error = errno;

    if (error) {
        if (error == EWOULDBLOCK || error == EAGAIN)
            (void)write_all(STDERR_FILENO, "ERROR state directory is busy\n", 30);
        else
            path_error(path, error);
        close(fd);
        fd = -1;
    }
    free(path);
    return fd;
}

static int publish_temp(const char *temp, const char *path)
{
    sigset_t block, before, pending;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    if (sigprocmask(SIG_BLOCK, &block, &before) < 0)
        return FIC_ERROR;

    int status;
    if (sigpending(&pending) < 0)
        status = FIC_ERROR;
    else if (interrupted || sigismember(&pending, SIGINT))
        status = FIC_CANCELLED;
    else
        status = rename(temp, path);
    int saved = errno;
    (void)sigprocmask(SIG_SETMASK, &before, NULL);
    errno = saved;
    return status;
}

int commit_file(const char *path, int (*write_contents)(int, const void *),
                const void *data)
{
    if (interrupted)
        return FIC_CANCELLED;
    size_t length = strlen(path) + sizeof ".tmp.XXXXXX";
    char *temp = malloc(length);
    if (!temp) {
        path_error(path, errno);
        return FIC_ERROR;
    }
    strcpy(temp, path);
    strcat(temp, ".tmp.XXXXXX");
    int fd = mkstemp(temp);
    if (fd < 0) {
        path_error(path, errno);
        free(temp);
        return FIC_ERROR;
    }

    int status = write_contents(fd, data);
    if (status == 0) {
        do {
            status = fsync(fd);
        } while (status < 0 && errno == EINTR && !interrupted);
    }
    int saved = errno;
    if (close(fd) < 0 && status == 0) {
        status = FIC_ERROR;
        saved = errno;
    }
    if (interrupted)
        status = FIC_CANCELLED;
    if (status == 0) {
        status = publish_temp(temp, path);
        saved = errno;
    }
    if (status != 0) {
        (void)unlink(temp);
        if (status == FIC_ERROR)
            path_error(path, saved);
    }
    free(temp);
    return status;
}
