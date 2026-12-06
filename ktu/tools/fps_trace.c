/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "fps_probe.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct fps_trace {
    const char *root;
    int procfd, fd, made_event, made_instance;
    char name[64], instance[256];
    pid_t tids[FPS_MAX_THREADS];
    int n_tids;
    char line[1024];
    size_t used;
    int skipping;
};

static int write_node(const char *path, const char *s, int flags)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC | flags);
    if (fd < 0) return -1;
    size_t size = strlen(s);
    ssize_t n;
    do { n = write(fd, s, size); } while (n < 0 && errno == EINTR);
    int err = errno;
    close(fd);
    if (n == (ssize_t)size) return 0;
    errno = n < 0 ? err : EIO;
    return -1;
}

static int instance_write(const struct fps_trace *t, const char *node, const char *s, int flags)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", t->instance, node);
    return write_node(path, s, flags);
}

int fps_trace_refresh(struct fps_trace *t)
{
    pid_t tids[FPS_MAX_THREADS];
    int n = fps_tids(t->procfd, tids, FPS_MAX_THREADS);
    if (n < 0) return -1;
    if (n == t->n_tids && !memcmp(tids, t->tids, (size_t)n * sizeof tids[0])) return 0;
    char list[FPS_MAX_THREADS * 12 + 1];
    size_t end = 0;
    for (int i = 0; i < n; ++i)
        end += (size_t)snprintf(list + end, sizeof list - end, "%d\n", (int)tids[i]);
    /* O_TRUNC replaces the private set; most kernels accept PAGE_SIZE chunks
     * in this node, so append the remaining batches with complete PID tokens.
     * Leave tracing disabled on any failure rather than sampling everything. */
    if (instance_write(t, "tracing_on", "0\n", 0) < 0) return -1;
    size_t begin = 0;
    while (begin < end) {
        size_t stop = begin + 1024 < end ? begin + 1024 : end;
        while (list[stop - 1] != '\n') --stop;
        char saved = list[stop];
        list[stop] = 0;
        if (instance_write(t, "set_event_pid", list + begin, begin ? 0 : O_TRUNC) < 0)
            return -1;
        list[stop] = saved;
        begin = stop;
    }
    if (instance_write(t, "tracing_on", "1\n", 0) < 0) return -1;
    memcpy(t->tids, tids, (size_t)n * sizeof tids[0]);
    t->n_tids = n;
    return 0;
}

void fps_trace_close(struct fps_trace *t)
{
    if (!t) return;
    int err = errno;
    if (t->fd >= 0) close(t->fd);
    if (t->made_instance) {
        (void)instance_write(t, "tracing_on", "0\n", 0);
        if (t->made_event) {
            char node[128];
            snprintf(node, sizeof node, "events/uprobes/%s/enable", t->name);
            (void)instance_write(t, node, "0\n", 0);
        }
        if (rmdir(t->instance) < 0)
            fprintf(stderr, "ktufps: remove trace instance: %s\n", strerror(errno));
    }
    if (t->made_event) {
        char events[256], cmd[96];
        snprintf(events, sizeof events, "%s/uprobe_events", t->root);
        snprintf(cmd, sizeof cmd, "-:uprobes/%s\n", t->name);
        if (write_node(events, cmd, O_APPEND) < 0)
            fprintf(stderr, "ktufps: remove probe %s: %s\n", t->name, strerror(errno));
    }
    free(t);
    errno = err;
}

struct fps_trace *fps_trace_open(int procfd, const char *path, uint64_t off)
{
    const char *root = "/sys/kernel/tracing";
    if (access("/sys/kernel/tracing/uprobe_events", W_OK) < 0) {
        root = "/sys/kernel/debug/tracing";
        if (access("/sys/kernel/debug/tracing/uprobe_events", W_OK) < 0) return NULL;
    }
    struct fps_trace *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->procfd = procfd;
    t->root = root;
    t->fd = -1;
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) goto fail;
    snprintf(t->name, sizeof t->name, "ktu_fps_%d_%lx_%lx", (int)getpid(),
             (unsigned long)ts.tv_sec, (unsigned long)ts.tv_nsec);
    snprintf(t->instance, sizeof t->instance, "%s/instances/%s", root, t->name);
    if (mkdir(t->instance, 0700) < 0) goto fail;
    t->made_instance = 1;
    if (instance_write(t, "tracing_on", "0\n", 0) < 0) goto fail;
    /* Only change options inside this instance. `mono` prevents discontinuities
     * when a renderer migrates between CPU cores. Some builds only have global. */
    if (instance_write(t, "trace_clock", "mono\n", 0) < 0 &&
        instance_write(t, "trace_clock", "global\n", 0) < 0) goto fail;
    if (instance_write(t, "trace_options", "context-info\n", 0) < 0) goto fail;
    if (instance_write(t, "trace_options", "noevent-fork\n", 0) < 0 &&
        errno != EINVAL && errno != ENOENT) goto fail;
    (void)instance_write(t, "trace_options", "norecord-tgid\n", 0);
    (void)instance_write(t, "trace_options", "nolatency-format\n", 0);
    (void)instance_write(t, "trace_options", "nosym-addr\n", 0);

    char events[256], cmd[4608], node[128], pipe[320];
    snprintf(events, sizeof events, "%s/uprobe_events", root);
    int n = snprintf(cmd, sizeof cmd, "p:uprobes/%s %s:0x%" PRIx64 "\n", t->name, path, off);
    if (n < 0 || (size_t)n >= sizeof cmd) { errno = ENAMETOOLONG; goto fail; }
    if (write_node(events, cmd, O_APPEND) < 0) goto fail;
    t->made_event = 1;
    /* No event is enabled until the instance has accepted a non-empty PID set. */
    if (fps_trace_refresh(t) < 0) goto fail;
    snprintf(node, sizeof node, "events/uprobes/%s/enable", t->name);
    if (instance_write(t, node, "1\n", 0) < 0) goto fail;
    snprintf(pipe, sizeof pipe, "%s/trace_pipe", t->instance);
    t->fd = open(pipe, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (t->fd < 0) goto fail;
    return t;
fail:
    fps_trace_close(t);
    return NULL;
}

static int digit(char c) { return c >= '0' && c <= '9'; }
static int space(char c) { return c == ' ' || c == '\t'; }

static int parse_event(const char *p, const char *name, uint64_t *ns)
{
    while (space(*p)) ++p;
    if (!digit(*p)) {
        while (*p && !space(*p)) ++p; /* optional IRQ/preemption flags */
        while (space(*p)) ++p;
    }
    uint64_t sec = 0, frac = 0;
    if (!digit(*p)) return 0;
    while (digit(*p)) {
        unsigned int next = (unsigned int)(*p++ - '0');
        if (sec > (UINT64_MAX / 1000000000ULL - next) / 10) return 0;
        sec = sec * 10 + next;
    }
    if (*p++ != '.') return 0;
    int n = 0;
    while (digit(*p)) {
        if (++n > 9) return 0;
        frac = frac * 10 + (unsigned int)(*p++ - '0');
    }
    if (!n || *p++ != ':') return 0;
    while (n++ < 9) frac *= 10;
    while (space(*p)) ++p;
    size_t size = strlen(name);
    if (strncmp(p, name, size) || p[size] != ':') return 0;
    uint64_t whole = sec * 1000000000ULL;
    if (frac > UINT64_MAX - whole || !(whole + frac)) return 0;
    *ns = whole + frac;
    return 1;
}

static int parse_line(const char *line, const char *name, pid_t *tid, uint64_t *ns)
{
    /* A task comm can contain spaces, dashes, and strings like "[1]".
     * Walk past those unless they precede the real event's timestamp. */
    for (const char *cpu = strchr(line, '['); cpu; cpu = strchr(cpu + 1, '[')) {
        if (cpu == line || !space(cpu[-1])) continue;
        const char *p = cpu + 1;
        if (!digit(*p)) continue;
        while (digit(*p)) ++p;
        if (*p != ']' || !space(p[1]) || !parse_event(p + 1, name, ns)) continue;
        const char *end = cpu;
        while (end > line && space(end[-1])) --end;
        if (end > line && end[-1] == ')') { /* record-tgid on some kernels */
            --end;
            while (end > line && (digit(end[-1]) || space(end[-1]) || end[-1] == '-')) --end;
            if (end == line || end[-1] != '(') continue;
            --end;
            while (end > line && space(end[-1])) --end;
        }
        const char *begin = end;
        while (begin > line && digit(begin[-1])) --begin;
        if (begin == end || begin == line || begin[-1] != '-') continue;
        errno = 0;
        char *parsed;
        long id = strtol(begin, &parsed, 10);
        if (errno || parsed != end || id <= 0 || id > INT_MAX) continue;
        *tid = (pid_t)id;
        return 1;
    }
    return 0;
}

static void feed(struct fps_trace *t, const char *data, size_t size, fps_event event, void *ctx)
{
    for (size_t i = 0; i < size; ++i) {
        char c = data[i];
        if (c == '\n') {
            if (!t->skipping) {
                pid_t tid;
                uint64_t ns;
                t->line[t->used] = 0;
                if (parse_line(t->line, t->name, &tid, &ns) && fps_has_tid(t->procfd, tid))
                    event(ctx, tid, ns);
            }
            t->used = 0;
            t->skipping = 0;
        } else if (!t->skipping) {
            if (t->used == sizeof t->line - 1 || !c) t->skipping = 1;
            else t->line[t->used++] = c;
        }
    }
}

int fps_trace_drain(struct fps_trace *t, fps_event event, void *ctx)
{
    char buf[8192];
    for (int i = 0; i < 16; ++i) {
        ssize_t n = read(t->fd, buf, sizeof buf);
        if (n > 0) feed(t, buf, (size_t)n, event, ctx);
        else if (!n || errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        else return -1;
    }
    return 0;
}
