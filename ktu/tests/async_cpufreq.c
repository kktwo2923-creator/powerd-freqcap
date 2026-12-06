/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A fixture-only sysfs shim. A write stores a QoS request immediately but
 * scaling_max_freq still returns the pre-write effective limit once. The
 * next read observes the workqueue's update. Ordinary files are untouched. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int (*open_real)(const char *, int, ...);
static ssize_t (*write_real)(int, const void *, size_t);
static struct slot {
    char path[PATH_MAX];
    char request[40];
    size_t request_len;
    int stale_reads;
} queue[8];

static struct slot *slot_for(const char *path)
{
    const char *prefix = getenv("KTU_TEST_ASYNC_CPU_ROOT");
    const char *name = strrchr(path, '/');
    if (!prefix || !*prefix || strncmp(path, prefix, strlen(prefix)) ||
        path[strlen(prefix)] != '/' || !name || strcmp(name, "/scaling_max_freq") ||
        strlen(path) >= sizeof queue[0].path) return NULL;
    for (size_t i = 0; i < sizeof queue / sizeof queue[0]; ++i) {
        if (!queue[i].path[0]) strcpy(queue[i].path, path);
        if (!strcmp(queue[i].path, path)) return &queue[i];
    }
    return NULL;
}

int open(const char *path, int flags, ...)
{
    if (!open_real) open_real = dlsym(RTLD_NEXT, "open");
    if (!write_real) write_real = dlsym(RTLD_NEXT, "write");
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
    }
    struct slot *s = slot_for(path);
    if (s && (flags & O_ACCMODE) == O_RDONLY && s->request_len) {
        if (s->stale_reads) --s->stale_reads;
        else {
            int fd = open_real(path, O_WRONLY | O_TRUNC);
            if (fd >= 0) { write_real(fd, s->request, s->request_len); close(fd); }
            s->request_len = 0;
        }
    }
    return open_real(path, s ? flags & ~O_TRUNC : flags, mode);
}

ssize_t write(int fd, const void *data, size_t size)
{
    if (!write_real) write_real = dlsym(RTLD_NEXT, "write");
    char link[40], path[PATH_MAX];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    if (n > 0 && n < (ssize_t)sizeof path - 1 && size > 0 && size < sizeof queue[0].request) {
        path[n] = '\0';
        struct slot *s = slot_for(path);
        if (s) {
            memcpy(s->request, data, size);
            s->request_len = size;
            s->stale_reads = 1;
            return (ssize_t)size;
        }
    }
    return write_real(fd, data, size);
}
