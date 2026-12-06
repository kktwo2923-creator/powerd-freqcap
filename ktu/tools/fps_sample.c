/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "fps_sample.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MS UINT64_C(1000000)

struct track {
    pid_t tid;
    unsigned int n;
    uint64_t last, sum;
    unsigned int hist[FPS_HIST];
};

struct fps_stats {
    struct track track[FPS_MAX_THREADS];
    uint64_t events;
};

struct fps_stats *fps_stats_new(void) { return calloc(1, sizeof(struct fps_stats)); }
void fps_stats_free(struct fps_stats *s) { free(s); }
void fps_stats_reset(struct fps_stats *s) { memset(s, 0, sizeof *s); }

void fps_stats_event(void *ctx, pid_t tid, uint64_t ns)
{
    struct fps_stats *s = ctx;
    if (tid <= 0 || !ns) return;
    ++s->events;
    unsigned int i = ((unsigned int)tid * 2654435761U) & (FPS_MAX_THREADS - 1);
    struct track *t = NULL, *old = &s->track[i];
    for (unsigned int probes = 0; probes < FPS_MAX_THREADS; ++probes) {
        struct track *x = &s->track[i];
        if (x->tid == tid || !x->tid) { t = x; break; }
        if (x->last < old->last) old = x;
        i = (i + 1U) & (FPS_MAX_THREADS - 1);
    }
    if (!t) { t = old; memset(t, 0, sizeof *t); }
    t->tid = tid;
    if (ns <= t->last) return; /* trace records can arrive out of order across CPUs */
    uint64_t prev = t->last;
    t->last = ns;
    if (!prev) return;
    uint64_t d = ns - prev;
    if (d < MS || d >= FPS_HIST * MS) return; /* coalesced submissions or an idle gap */
    ++t->n;
    t->sum += d;
    ++t->hist[d / MS];
}

void fps_stats_window(struct fps_stats *s, struct fps_result *out)
{
    struct track *best = NULL;
    for (size_t i = 0; i < FPS_MAX_THREADS; ++i) {
        struct track *t = &s->track[i];
        if (t->n >= FPS_MIN_SAMPLES && (!best || t->n > best->n ||
            (t->n == best->n && t->tid < best->tid))) best = t;
    }
    *out = (struct fps_result){.events = s->events};
    if (best) {
        out->tid = best->tid;
        out->samples = best->n;
        out->fps = 1e9 * best->n / (double)best->sum;
        out->avg_us = (best->sum / best->n + 500U) / 1000U;
        uint64_t rank = ((uint64_t)best->n * 95 + 99) / 100, seen = 0;
        for (size_t i = 1; i < FPS_HIST; ++i) {
            seen += best->hist[i];
            if (seen >= rank) { out->p95_us = (i + 1U) * 1000U; break; }
        }
    }
    s->events = 0;
    for (size_t i = 0; i < FPS_MAX_THREADS; ++i) {
        struct track *t = &s->track[i];
        if (!t->n) continue;
        t->n = 0;
        t->sum = 0;
        memset(t->hist, 0, sizeof t->hist);
    }
}

int fps_status_open(struct fps_status *s, const char *path)
{
    *s = (struct fps_status){.dirfd = -1, .lockfd = -1, .path = path};
    if (!path) return 0;
    s->storage = strdup(path);
    if (!s->storage) return -1;
    char *slash = strrchr(s->storage, '/');
    const char *dir = ".";
    s->name = s->storage;
    if (slash) {
        *slash = 0;
        s->name = slash + 1;
        dir = *s->storage ? s->storage : "/";
    }
    if (!*s->name || !strcmp(s->name, ".") || !strcmp(s->name, "..") || strlen(s->name) > 180) {
        errno = EINVAL;
        goto fail;
    }
    s->dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (s->dirfd < 0 && errno == ENOENT && slash) {
        if (mkdir(dir, 0755) < 0 && errno != EEXIST) goto fail;
        s->dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    }
    if (s->dirfd < 0) goto fail;
    char lock[192];
    snprintf(lock, sizeof lock, ".%s.lock", s->name);
    s->lockfd = openat(s->dirfd, lock, O_RDONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (s->lockfd < 0) goto fail;
    struct stat st;
    if (fstat(s->lockfd, &st) < 0) goto fail;
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid()) { errno = EINVAL; goto fail; }
    if (flock(s->lockfd, LOCK_EX | LOCK_NB) < 0) goto fail;
    return 0;
fail:
    fps_status_close(s);
    return -1;
}

int fps_status_write(const struct fps_status *s, pid_t target, const char *backend,
                     const char *state, const struct fps_result *r)
{
    if (!s->path) return 0;
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) < 0) return -1;
    char tmp[256], body[640], fps[32] = "", avg[32] = "", p95[32] = "";
    int valid = !strcmp(state, "ok") && r && r->samples >= FPS_MIN_SAMPLES;
    if (valid) {
        snprintf(fps, sizeof fps, "%.1f", r->fps);
        snprintf(avg, sizeof avg, "%" PRIu64, r->avg_us);
        snprintf(p95, sizeof p95, "%" PRIu64, r->p95_us);
    }
    int n = snprintf(body, sizeof body,
        "version=1\nstate=%s\nmetric=buffer_submit\nbackend=%s\npid=%d\ntid=%d\n"
        "updated_boottime_ms=%" PRIu64 "\nevents=%" PRIu64 "\nsamples=%u\nfps=%s\navg_us=%s\np95_us=%s\n",
        state, backend, (int)target, valid ? (int)r->tid : 0,
        (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / MS,
        r ? r->events : 0, valid ? r->samples : 0, fps, avg, p95);
    if (n < 0 || (size_t)n >= sizeof body) { errno = EOVERFLOW; return -1; }
    snprintf(tmp, sizeof tmp, ".%s.%d.%lx.tmp", s->name, (int)getpid(), (unsigned long)ts.tv_nsec);
    int fd = openat(s->dirfd, tmp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    size_t done = 0;
    int err = 0;
    while (done < (size_t)n) {
        ssize_t w = write(fd, body + done, (size_t)n - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { err = w < 0 ? errno : EIO; break; }
        done += (size_t)w;
    }
    if (close(fd) < 0 && !err) err = errno;
    if (!err && renameat(s->dirfd, tmp, s->dirfd, s->name) < 0) err = errno;
    if (err) { unlinkat(s->dirfd, tmp, 0); errno = err; return -1; }
    return 0;
}

void fps_status_close(struct fps_status *s)
{
    int err = errno;
    if (s->lockfd >= 0) close(s->lockfd);
    if (s->dirfd >= 0) close(s->dirfd);
    free(s->storage);
    *s = (struct fps_status){.dirfd = -1, .lockfd = -1};
    errno = err;
}
