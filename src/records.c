#include "fic.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

char *join_path(const char *parent, const char *name)
{
    size_t prefix = strlen(parent);
    size_t suffix = strlen(name);
    int slash = prefix && parent[prefix - 1] != '/';
    char *result = malloc(prefix + slash + suffix + 1);
    if (!result)
        return NULL;
    memcpy(result, parent, prefix);
    if (slash)
        result[prefix++] = '/';
    memcpy(result + prefix, name, suffix + 1);
    return result;
}

int write_all(int fd, const void *data, size_t len)
{
    const char *next = data;
    while (len) {
        ssize_t n = write(fd, next, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (!n) {
            errno = EIO;
            return -1;
        }
        next += n;
        len -= (size_t)n;
    }
    return 0;
}

static const char digits[] = "0123456789abcdef";

int write_escaped(int fd, const char *path)
{
    const unsigned char *start = (const unsigned char *)path;
    const unsigned char *p = start;
    for (; *p; ++p) {
        if (*p == '\\' || *p < 32 || *p == 127) {
            char escaped[] = {'\\', 'x', digits[*p >> 4], digits[*p & 15]};
            if (write_all(fd, start, (size_t)(p - start)) < 0 ||
                write_all(fd, escaped, sizeof escaped) < 0)
                return -1;
            start = p + 1;
        }
    }
    return write_all(fd, start, (size_t)(p - start));
}

void path_error(const char *path, int error)
{
    const char *message = strerror(error);
    if (write_all(STDERR_FILENO, "ERROR ", 6) < 0 ||
        write_escaped(STDERR_FILENO, path) < 0 ||
        write_all(STDERR_FILENO, ": ", 2) < 0 ||
        write_all(STDERR_FILENO, message, strlen(message)) < 0)
        return;
    (void)write_all(STDERR_FILENO, "\n", 1);
}

char *hex_encode(const char *data)
{
    size_t len = strlen(data);
    char *hex = malloc(len * 2 + 1);
    if (!hex)
        return NULL;
    for (size_t i = 0; i < len; ++i) {
        unsigned char byte = (unsigned char)data[i];
        hex[2 * i] = digits[byte >> 4];
        hex[2 * i + 1] = digits[byte & 15];
    }
    hex[len * 2] = '\0';
    return hex;
}

static int hex_digit(unsigned char byte)
{
    const char *p = byte ? strchr(digits, byte) : NULL;
    return p ? (int)(p - digits) : -1;
}

char *hex_decode(const char *data)
{
    size_t len = strlen(data);
    if (!len || len % 2) {
        errno = EINVAL;
        return NULL;
    }
    char *decoded = malloc(len / 2 + 1);
    if (!decoded)
        return NULL;
    for (size_t i = 0; i < len; i += 2) {
        int hi = hex_digit((unsigned char)data[i]);
        int lo = hex_digit((unsigned char)data[i + 1]);
        if (hi < 0 || lo < 0 || (hi == 0 && lo == 0)) {
            free(decoded);
            errno = EINVAL;
            return NULL;
        }
        decoded[i / 2] = (char)(hi * 16 + lo);
    }
    decoded[len / 2] = '\0';
    return decoded;
}

int write_entry(int fd, const struct entry *entry)
{
    char *path = hex_encode(entry->path);
    if (!path)
        return -1;
    char suffix[96];
    int len = snprintf(suffix, sizeof suffix, "\t%" PRIuMAX "\t%" PRIdMAX
                       "\t%ld\t%08" PRIx32 "\n", entry->size, entry->mtime_sec,
                       entry->mtime_nsec, entry->crc);
    int status = write_all(fd, path, strlen(path));
    free(path);
    if (status < 0)
        return -1;
    if (len < 0 || (size_t)len >= sizeof suffix) {
        errno = EOVERFLOW;
        return -1;
    }
    return write_all(fd, suffix, (size_t)len);
}

static int relative_path(const char *path)
{
    while (1) {
        size_t len = strcspn(path, "/");
        if (!len || (len == 1 && path[0] == '.') ||
            (len == 2 && path[0] == '.' && path[1] == '.'))
            return 0;
        if (!path[len])
            return 1;
        path += len + 1;
    }
}

static int decimal(const char *text, int sign)
{
    if (sign && *text == '-')
        ++text;
    return *text && text[strspn(text, "0123456789")] == '\0';
}

static int parse_fields(char *record, struct entry *entry)
{
    char *part[5] = {record};
    for (size_t i = 1; i < 5; ++i) {
        char *tab = strchr(part[i - 1], '\t');
        if (!tab)
            return -1;
        *tab = '\0';
        part[i] = tab + 1;
    }
    if (!decimal(part[1], 0) || !decimal(part[2], 1) ||
        !decimal(part[3], 0) || strlen(part[4]) != 8 ||
        strspn(part[4], digits) != 8)
        return -1;

    errno = 0;
    entry->size = strtoumax(part[1], NULL, 10);
    entry->mtime_sec = strtoimax(part[2], NULL, 10);
    entry->mtime_nsec = strtol(part[3], NULL, 10);
    entry->crc = (uint32_t)strtoul(part[4], NULL, 16);
    if (errno || entry->mtime_nsec > 999999999)
        return -1;
    entry->path = hex_decode(part[0]);
    if (!entry->path)
        return errno == ENOMEM ? -2 : -1;
    if (!relative_path(entry->path)) {
        free(entry->path);
        return -1;
    }
    return 0;
}

int append_record(struct entries *entries, char *record)
{
    struct entry entry = {0};
    int status = parse_fields(record, &entry);
    if (status < 0) {
        if (status == -1)
            errno = EINVAL;
        return -1;
    }
    if (entries->count == entries->capacity) {
        if (entries->capacity > SIZE_MAX / sizeof entry / 2) {
            free(entry.path);
            errno = ENOMEM;
            return -1;
        }
        size_t capacity = entries->capacity ? entries->capacity * 2 : 64;
        struct entry *grown = realloc(entries->items, capacity * sizeof entry);
        if (!grown) {
            free(entry.path);
            return -1;
        }
        entries->items = grown;
        entries->capacity = capacity;
    }
    entries->items[entries->count++] = entry;
    return 0;
}

static int order_entries(const void *left, const void *right)
{
    const struct entry *a = left;
    const struct entry *b = right;
    return strcmp(a->path, b->path);
}

int sort_entries(struct entries *entries)
{
    if (entries->count > 1)
        qsort(entries->items, entries->count, sizeof *entries->items, order_entries);
    for (size_t i = 1; i < entries->count; ++i) {
        if (!strcmp(entries->items[i - 1].path, entries->items[i].path)) {
            errno = EINVAL;
            return -1;
        }
    }
    return 0;
}

void free_entries(struct entries *entries)
{
    for (size_t i = 0; i < entries->count; ++i)
        free(entries->items[i].path);
    free(entries->items);
}
