/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "fps_probe.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

int fps_proc_open(pid_t pid)
{
    char path[40];
    if (pid <= 0) { errno = EINVAL; return -1; }
    snprintf(path, sizeof path, "/proc/%d", (int)pid);
    return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static int compare_tid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;
    return (x > y) - (x < y);
}

int fps_tids(int procfd, pid_t *out, size_t max)
{
    int fd = openat(procfd, "task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *dir = fdopendir(fd);
    if (!dir) { int err = errno; close(fd); errno = err; return -1; }
    size_t n = 0;
    int err = 0;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) { err = errno; break; }
        if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
        char *end;
        long v = strtol(de->d_name, &end, 10);
        if (*end || v <= 0 || v > INT_MAX) continue;
        if (n == max) { err = E2BIG; break; }
        out[n++] = (pid_t)v;
    }
    closedir(dir);
    if (err || !n) { errno = err ? err : ESRCH; return -1; }
    qsort(out, n, sizeof out[0], compare_tid);
    return (int)n;
}

int fps_has_tid(int procfd, pid_t tid)
{
    char task[32];
    snprintf(task, sizeof task, "task/%d", (int)tid);
    int fd = openat(procfd, task, O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static int android_libgui(const char *path)
{
    static const char *const prefixes[] = {"/system/", "/system_ext/", "/product/", "/apex/",
                                            "/vendor/", "/odm/"};
    const char *base = strrchr(path, '/');
    if (!base || strcmp(base + 1, "libgui.so") ||
        strpbrk(path, "\t\n\r :\\#") || strstr(path, "/../") || strstr(path, "/./")) return 0;
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++)
        if (!strncmp(path, prefixes[i], strlen(prefixes[i]))) return 1;
    return 0;
}

int fps_libgui(int procfd, char *out, size_t cap)
{
    int fd = openat(procfd, "maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "r");
    if (!f) { int err = errno; close(fd); errno = err; return -1; }
    char line[8192];
    int err = ENOENT, found = 0;
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        if (!len || line[len - 1] != '\n') {
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        line[len - 1] = 0;
        unsigned int maj, min;
        unsigned long long ino;
        char perm[5];
        int start = 0;
        unsigned long long low, high, off;
        if (sscanf(line, "%llx-%llx %4s %llx %x:%x %llu %n", &low, &high, perm, &off,
                   &maj, &min, &ino, &start) != 7 || low >= high ||
            !start || strlen(perm) != 4 || perm[2] != 'x' || !ino) continue;
        const char *path = line + start;
        if (!android_libgui(path)) continue;
        struct stat st;
        if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || (unsigned long long)st.st_ino != ino ||
            major(st.st_dev) != maj || minor(st.st_dev) != min) continue;
        if (strlen(path) >= cap) { err = ENAMETOOLONG; break; }
        if (found && strcmp(out, path)) { err = ENOTUNIQ; break; }
        strcpy(out, path);
        found = 1;
    }
    if (ferror(f)) err = errno ? errno : EIO;
    fclose(f);
    if (err != ENOENT || !found) { errno = err; return -1; }
    return 0;
}
