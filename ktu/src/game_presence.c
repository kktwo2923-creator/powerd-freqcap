/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "game_presence.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/vfs.h>

/* Android's cached bands start at 900. Invisible activities may still be
 * running (e.g. previous app or perceptible), and are intentionally accepted. */
#define CACHED_ADJ 900
#define MISS_SCAN_MS 3000
#ifndef KTU_GAME_CGROUP2_ROOT
#define KTU_GAME_CGROUP2_ROOT "/sys/fs/cgroup"
#endif
#ifndef KTU_GAME_FREEZER_ROOT
#define KTU_GAME_FREEZER_ROOT "/dev/freezer"
#endif

static ssize_t read_proc(int dir, const char *name, char *buf, size_t n)
{
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used < n) {
        ssize_t got = read(fd, buf + used, n - used);
        if (got == 0) break;
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { close(fd); return -1; }
        used += (size_t)got;
        /* cmdline can have more args; only the first NUL-terminated field matters. */
        if (!strcmp(name, "cmdline") && memchr(buf, '\0', used)) break;
    }
    close(fd);
    return (ssize_t)used;
}

static bool main_package(int dir, char pkg[256])
{
    ssize_t got = read_proc(dir, "cmdline", pkg, 256);
    if (got < 2 || !memchr(pkg, '\0', (size_t)got) || !strchr(pkg, '.')) return false;
    bool first = true;
    for (const unsigned char *s = (const unsigned char *)pkg; *s; ++s) {
        if (*s == '.') {
            if (first) return false;
            first = true;
            continue;
        }
        bool alpha = (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z');
        if (!alpha && (first || (*s != '_' && (*s < '0' || *s > '9')))) return false;
        first = false;
    }
    return !first;
}

static unsigned long long start_ticks(int dir, const char *pid)
{
    char buf[2048];
    ssize_t got = read_proc(dir, "stat", buf, sizeof buf - 1);
    if (got <= 0 || (size_t)got == sizeof buf - 1 || memchr(buf, '\0', (size_t)got)) return 0;
    buf[got] = '\0';
    size_t n = strlen(pid);
    if ((size_t)got < n + 7 || strncmp(buf, pid, n) || buf[n] != ' ' || buf[n + 1] != '(') return 0;
    const char *p = strrchr(buf + n + 2, ')');
    if (!p || p + 3 >= buf + got || p[1] != ' ' || p[3] != ' ' || !strchr("RSDI", p[2])) return 0;
    p += 4; /* field 4 follows the state; comm can itself contain ')'. */
    for (int i = 4; i < 22; ++i) {
        if (*p == '-') ++p;
        size_t digits = strspn(p, "0123456789");
        if (!digits || p[digits] != ' ') return 0;
        p += digits + 1;
    }
    if (*p < '1' || *p > '9') return 0;
    char *end;
    errno = 0;
    unsigned long long tick = strtoull(p, &end, 10);
    return errno || (*end != ' ' && *end != '\n') ? 0 : tick;
}

static bool non_cached(int dir)
{
    char buf[32], *end;
    ssize_t got = read_proc(dir, "oom_score_adj", buf, sizeof buf - 1);
    if (got <= 0 || (size_t)got == sizeof buf - 1 || memchr(buf, '\0', (size_t)got)) return false;
    buf[got] = '\0';
    errno = 0;
    long adj = strtol(buf, &end, 10);
    if (errno || end == buf || adj < -1000 || adj >= CACHED_ADJ) return false;
    while (*end == '\n' || *end == ' ' || *end == '\t') ++end;
    return !*end;
}

static bool safe_cgroup_path(const char *path)
{
    if (*path != '/') return false;
    for (const char *p = path + 1; *p;) {
        size_t n = strcspn(p, "/");
        if (!n || (p[0] == '.' && (n == 1 || (n == 2 && p[1] == '.')))) return false;
        p += n;
        if (*p) ++p;
    }
    return true;
}

static bool frozen_at(const char *root, const char *path, const char *node, const char *value, bool exact)
{
    if (!safe_cgroup_path(path)) return false;
    char full[1024];
    int n = snprintf(full, sizeof full, "%s%s/%s", root, !strcmp(path, "/") ? "" : path, node);
    if (n <= 0 || (size_t)n >= sizeof full) return false;
    char buf[512], *save = NULL;
    ssize_t got = read_proc(AT_FDCWD, full, buf, sizeof buf - 1);
    if (got <= 0 || (size_t)got == sizeof buf - 1 || memchr(buf, '\0', (size_t)got)) return false;
    buf[got] = '\0';
    for (char *s = strtok_r(buf, "\n", &save); s; s = strtok_r(NULL, "\n", &save)) {
        if (!strcmp(s, value) || (!exact && !strcmp(s, "FREEZING"))) return true;
    }
    return false;
}

static bool process_frozen(int dir)
{
    /* These files are optional on OEM kernels. Only positive freezer evidence
     * can disqualify an otherwise valid non-cached process. */
    char buf[4096], *save = NULL;
    ssize_t got = read_proc(dir, "cgroup", buf, sizeof buf - 1);
    if (got <= 0 || (size_t)got == sizeof buf - 1 || memchr(buf, '\0', (size_t)got)) return false;
    buf[got] = '\0';
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *controllers = strchr(line, ':');
        if (!controllers) continue;
        *controllers++ = '\0';
        char *path = strchr(controllers, ':');
        if (!path) continue;
        *path++ = '\0';
        if (!strcmp(line, "0") && !*controllers) {
            if (frozen_at(KTU_GAME_CGROUP2_ROOT, path, "cgroup.events", "frozen 1", true)) return true;
        } else if (!strcmp(controllers, "freezer") &&
                   frozen_at(KTU_GAME_FREEZER_ROOT, path, "freezer.state", "FROZEN", false)) return true;
    }
    return false;
}

/* A directory FD pins a particular /proc entry while it is being checked.
 * A matching name alone is insufficient, including :remote processes, paths
 * and a stale PID once reused for another program. */
static unsigned long long probe(int root, const char *name, char pkg[256],
                                unsigned long long previous, const char *old_pkg,
                                game_match_fn matches, void *context)
{
    int dir = openat(root, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) return 0;
    unsigned long long tick = 0;
    if (main_package(dir, pkg) && (!old_pkg || !strcmp(old_pkg, pkg)) &&
        matches(pkg, context) && non_cached(dir)) {
        tick = start_ticks(dir, name);
        if ((previous && tick != previous) || (tick && process_frozen(dir))) tick = 0;
    }
    close(dir);
    return tick;
}

static pid_t parse_pid(const char *s)
{
    if (*s < '1' || *s > '9') return 0;
    long pid = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || pid > (INT_MAX - (*s - '0')) / 10) return 0;
        pid = pid * 10 + *s - '0';
    }
    return (pid_t)pid;
}

static int real_proc(int fd, const char *root)
{
    struct statfs fs;
    return !strcmp(root, "/proc") && !fstatfs(fd, &fs) && fs.f_type == 0x9fa0;
}

/* On procfs only, reject non-candidates by argv[0] before opening a
 * directory. A possible game always goes through the pinned probe above. */
static bool candidate(int fd, const struct dirent *e, game_match_fn matches, void *ctx)
{
    char path[32], cmd[256];
    size_t len = strlen(e->d_name);
    if (len + sizeof "/cmdline" > sizeof path) return true;
    memcpy(path, e->d_name, len);
    memcpy(path + len, "/cmdline", sizeof "/cmdline");
    int c = openat(fd, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (c < 0) return false;
    ssize_t n;
    do { n = read(c, cmd, sizeof cmd); } while (n < 0 && errno == EINTR);
    close(c);
    if (n <= 0) return false;
    if (!memchr(cmd, 0, (size_t)n)) return (size_t)n < sizeof cmd;
    return strchr(cmd, '.') && !strchr(cmd, ':') && matches(cmd, ctx);
}

const char *game_presence_update(struct game_presence *p, const char *proc_root, long long now_ms,
                                 game_match_fn matches, void *context)
{
    if (!p->pid && now_ms < p->next_scan_ms) return NULL;
    DIR *root = opendir(proc_root);
    char pkg[sizeof p->pkg];
    if (p->pid && root) {
        char name[32];
        snprintf(name, sizeof name, "%ld", (long)p->pid);
        if (probe(dirfd(root), name, pkg, p->start, p->pkg, matches, context)) {
            closedir(root);
            return p->pkg;
        }
    }
    p->pid = 0;
    p->start = 0;
    p->pkg[0] = '\0';
    p->next_scan_ms = now_ms + MISS_SCAN_MS;
    if (!root) return NULL;
    int filter = real_proc(dirfd(root), proc_root);
    for (struct dirent *e; (e = readdir(root));) {
        pid_t pid = parse_pid(e->d_name);
        if (pid <= 1 || (filter && !candidate(dirfd(root), e, matches, context))) continue;
        unsigned long long start = probe(dirfd(root), e->d_name, pkg, 0, NULL, matches, context);
        if (!start) continue;
        p->pid = pid;
        p->start = start;
        memcpy(p->pkg, pkg, strlen(pkg) + 1);
        break;
    }
    closedir(root);
    return p->pid ? p->pkg : NULL;
}
