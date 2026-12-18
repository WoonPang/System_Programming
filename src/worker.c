#include "fic.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct pending_line {
    char *data;
    size_t length;
    size_t capacity;
};

static int append_bytes(struct pending_line *line, const char *bytes, size_t count)
{
    if (count >= SIZE_MAX - line->length) {
        errno = ENOMEM;
        return -1;
    }
    size_t needed = line->length + count + 1;
    if (needed > line->capacity) {
        size_t size = needed <= SIZE_MAX / 2 ? needed * 2 : needed;
        char *grown = realloc(line->data, size);
        if (!grown)
            return -1;
        line->data = grown;
        line->capacity = size;
    }
    memcpy(line->data + line->length, bytes, count);
    line->length += count;
    line->data[line->length] = '\0';
    return 0;
}

static int consume_chunk(struct pending_line *line, const char *buffer,
                         size_t count, struct entries *out)
{
    while (count) {
        const char *newline = memchr(buffer, '\n', count);
        size_t piece = newline ? (size_t)(newline - buffer) : count;
        if (memchr(buffer, '\0', piece)) {
            errno = EINVAL;
            return -1;
        }
        if (append_bytes(line, buffer, piece) < 0)
            return -1;
        if (!newline)
            break;
        if (append_record(out, line->data) < 0)
            return -1;
        line->length = 0;
        buffer += piece + 1;
        count -= piece + 1;
    }
    return 0;
}

static int read_scan(int fd, struct entries *out)
{
    struct pending_line line = {0};
    struct pollfd watch = {.fd = fd, .events = POLLIN};
    int status = 0;
    while (!interrupted) {
        int ready = poll(&watch, 1, 100);
        if (ready == 0 || (ready < 0 && errno == EINTR))
            continue;
        if (ready < 0) {
            status = -1;
            break;
        }

        char buffer[8192];
        ssize_t count = read(fd, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || (!count && line.length)) {
            if (!count)
                errno = EINVAL;
            status = -1;
            break;
        }
        if (!count)
            break;
        if (consume_chunk(&line, buffer, (size_t)count, out) < 0) {
            status = -1;
            break;
        }
    }
    free(line.data);
    return status;
}

int collect_scan(const char *root, int lock_fd, struct entries *out)
{
    if (interrupted)
        return FIC_CANCELLED;
    int channel[2];
    if (pipe(channel) < 0) {
        path_error("pipe", errno);
        return FIC_ERROR;
    }
    pid_t child = fork();
    if (child < 0) {
        path_error("fork", errno);
        close(channel[0]);
        close(channel[1]);
        return FIC_ERROR;
    }
    if (!child) {
        close(channel[0]);
        close(lock_fd);
        _exit(scan_tree(root, channel[1]) == 0 ? 0 : 1);
    }

    close(channel[1]);
    int status = read_scan(channel[0], out);
    int pipe_error = errno;
    close(channel[0]);
    int child_status;
    pid_t reaped;
    do {
        if (status < 0 || interrupted)
            (void)kill(child, SIGKILL);
        reaped = waitpid(child, &child_status, WNOHANG);
        if (!reaped)
            (void)poll(NULL, 0, 20);
    } while (!reaped || (reaped < 0 && errno == EINTR));

    if (interrupted)
        return FIC_CANCELLED;
    if (reaped < 0) {
        path_error("waitpid", errno);
        return FIC_ERROR;
    }
    if (status < 0) {
        path_error("scan pipe", pipe_error);
        return FIC_ERROR;
    }
    if (!WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
        if (!WIFEXITED(child_status))
            path_error("scan child", EIO);
        return FIC_ERROR;
    }
    if (sort_entries(out) < 0) {
        path_error("scan records", errno);
        return FIC_ERROR;
    }
    return 0;
}
