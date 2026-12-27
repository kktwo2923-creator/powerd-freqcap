/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "gpu_cap.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef KTU_GPU_SYSFS_ROOT
#define KTU_GPU_SYSFS_ROOT "/sys"
#endif
#ifndef KTU_GPU_DEVFREQ_ROOT
#define KTU_GPU_DEVFREQ_ROOT KTU_GPU_SYSFS_ROOT "/class/devfreq"
#endif
#ifndef KTU_GPU_KGSL_ROOT
#define KTU_GPU_KGSL_ROOT KTU_GPU_SYSFS_ROOT "/class/kgsl/kgsl-3d0"
#endif

#define TEXT_SIZE (GPU_CAP_MAX_FREQS * 24 + 1)

enum { NONE, OWNED, INTENT, YIELDED };

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static int join(char out[GPU_CAP_PATH_SIZE], const char *dir, const char *name)
{
    int n = snprintf(out, GPU_CAP_PATH_SIZE, "%s/%s", dir, name);
    return n < 0 || n >= GPU_CAP_PATH_SIZE ? -1 : 0;
}

static int read_text(int fd, char *buf, size_t size)
{
    size_t used = 0;
    if (lseek(fd, 0, SEEK_SET) < 0) return -1;
    while (used < size - 1) {
        ssize_t n = read(fd, buf + used, size - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (n == 0) {
            if (memchr(buf, 0, used)) return -1;
            buf[used] = 0;
            return 0;
        }
        used += (size_t)n;
    }
    return -1;
}

static int open_file(const char *path, int flags, struct stat *st)
{
    int fd = open(path, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    int rc = fstat(fd, st);
    if (!rc && S_ISREG(st->st_mode)) return fd;
    int error = rc ? errno : EINVAL;
    close(fd);
    errno = error;
    return -1;
}

static int read_path(const char *path, char *buf, size_t size)
{
    struct stat st;
    int fd = open_file(path, O_RDONLY, &st);
    if (fd < 0) return -1;
    int rc = read_text(fd, buf, size);
    close(fd);
    return rc;
}

static int number(const char **p, unsigned long *value)
{
    if (**p < '0' || **p > '9') return -1;
    char *end;
    errno = 0;
    unsigned long n = strtoul(*p, &end, 10);
    if (errno) return -1;
    *p = end;
    *value = n;
    return 0;
}

static int value_from_fd(int fd, unsigned long *value)
{
    char buf[64];
    if (read_text(fd, buf, sizeof buf) != 0) return -1;
    const char *p = buf;
    while (space(*p)) p++;
    unsigned long n;
    if (number(&p, &n) != 0) return -1;
    while (space(*p)) p++;
    if (*p) return -1;
    *value = n;
    return 0;
}

static int read_value(const char *path, unsigned long *value)
{
    struct stat st;
    int fd = open_file(path, O_RDONLY, &st);
    if (fd < 0) return -1;
    int rc = value_from_fd(fd, value);
    close(fd);
    return rc;
}

static int is_kgsl(const struct gpu_cap *gpu)
{
    return strcmp(gpu->backend, "kgsl") == 0;
}

/* KGSL power-level indices descend from highest to lowest frequency. */
static int level_hz(const struct gpu_cap *gpu, unsigned long level, unsigned long *hz)
{
    if (level >= gpu->frequency_count) return -1;
    *hz = gpu->frequencies_hz[gpu->frequency_count - 1 - level];
    return 0;
}

static int read_min(const struct gpu_cap *gpu, unsigned long *min)
{
    if (read_value(gpu->min_path, min) != 0) return -1;
    if (is_kgsl(gpu)) return level_hz(gpu, *min, min);
    /* A missing explicit devfreq floor still has a hardware minimum OPP. */
    if (gpu->frequency_count && *min < gpu->frequencies_hz[0]) *min = gpu->frequencies_hz[0];
    return 0;
}

static int max_from_fd(const struct gpu_cap *gpu, int fd, unsigned long *hz)
{
    if (value_from_fd(fd, hz) != 0) return -1;
    if (is_kgsl(gpu)) return level_hz(gpu, *hz, hz);
    return *hz ? 0 : -1;
}

static int read_thermal(const struct gpu_cap *gpu, unsigned long *hz)
{
    *hz = 0;
    if (!is_kgsl(gpu)) return 0;
    return read_value(gpu->thermal_path, hz) == 0 ? level_hz(gpu, *hz, hz) : -1;
}

static int freq_compare(const void *left, const void *right)
{
    unsigned long a = *(const unsigned long *)left, b = *(const unsigned long *)right;
    return (a > b) - (a < b);
}

static int read_table(const char *path, struct gpu_cap *gpu)
{
    char text[TEXT_SIZE];
    if (read_path(path, text, sizeof text) != 0) return -1;
    const char *p = text;
    size_t n = 0;
    while (space(*p)) p++;
    while (*p) {
        unsigned long hz;
        if (n == GPU_CAP_MAX_FREQS || number(&p, &hz) != 0 || !hz || (*p && !space(*p)))
            return -1;
        gpu->frequencies_hz[n++] = hz;
        while (space(*p)) p++;
    }
    if (!n) return -1;
    if (is_kgsl(gpu)) {
        /* Never guess a level by sorting a table of unknown order. */
        for (size_t i = 1; i < n; ++i)
            if (gpu->frequencies_hz[i - 1] <= gpu->frequencies_hz[i]) return -1;
    }
    qsort(gpu->frequencies_hz, n, sizeof gpu->frequencies_hz[0], freq_compare);
    size_t unique = 1;
    for (size_t i = 1; i < n; i++)
        if (gpu->frequencies_hz[i] != gpu->frequencies_hz[unique - 1])
            gpu->frequencies_hz[unique++] = gpu->frequencies_hz[i];
    gpu->frequency_count = unique;
    return 0;
}

static int same_node(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int open_max_write(const struct gpu_cap *gpu, const struct stat *original)
{
    struct stat st;
    int fd = open_file(gpu->max_path, O_WRONLY, &st); /* no truncate on open */
    if (fd < 0) return -1;
    if (same_node(&st, original) && (st.st_mode & 0222)) return fd;
    close(fd);
    errno = EACCES;
    return -1;
}

/* Exact GPU identities, optionally with a leading platform MMIO address.
 * Do not accept substrings like 'gpu-ddr', 'gpubw' or 'gpu-memlat'. */
static int gpu_name(const char *name)
{
    static const char *const names[] = {
        "gpu", "kgsl-3d0", "qcom,kgsl-3d0", "adreno", "mali", "panfrost", "panthor",
        "pvr", "pvrsrvkm", "vivante", "etnaviv", "lima", "g3d", "mfg"
    };
    const char *dot = strchr(name, '.');
    if (dot && dot != name && strspn(name, "0123456789abcdefABCDEF") == (size_t)(dot - name))
        name = dot + 1;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(name, names[i]) == 0) return 1;
    return 0;
}

static int devfreq_is_gpu(const char *entry, const char *dir)
{
    if (gpu_name(entry)) return 1;
    char path[GPU_CAP_PATH_SIZE], name[128];
    if (join(path, dir, "name") != 0 || read_path(path, name, sizeof name) != 0) return 0;
    char *p = name, *end = name + strlen(name);
    while (space(*p)) p++;
    while (end > p && space(end[-1])) *--end = 0;
    return gpu_name(p);
}

static int probe_dir(struct gpu_cap *gpu, const char *dir, const char *backend)
{
    char table[GPU_CAP_PATH_SIZE];
    struct stat st;
    unsigned long min;
    gpu->backend = backend;
    int kgsl = is_kgsl(gpu);
    /* max_gpuclk and max_clock_mhz can update the thermal QoS request on
     * KGSL. Use the independent max_pwrlevel knob, never either clock store. */
    if (join(gpu->max_path, dir, kgsl ? "max_pwrlevel" : "max_freq") != 0 ||
        join(gpu->min_path, dir, kgsl ? "min_pwrlevel" : "min_freq") != 0 ||
        join(gpu->current_path, dir, kgsl ? "gpuclk" : "cur_freq") != 0 ||
        join(table, dir, kgsl ? "gpu_available_frequencies" : "available_frequencies") != 0 ||
        read_table(table, gpu) != 0 || read_min(gpu, &min) != 0) return -1;
    if (kgsl) {
        unsigned long thermal, count;
        if (join(gpu->thermal_path, dir, "thermal_pwrlevel") != 0 ||
            read_thermal(gpu, &thermal) != 0 || join(table, dir, "num_pwrlevels") != 0 ||
            read_value(table, &count) != 0 || count != gpu->frequency_count) return -1;
    }
    int read_fd = open_file(gpu->max_path, O_RDONLY, &st);
    if (read_fd < 0) return -1;
    int rc = max_from_fd(gpu, read_fd, &gpu->max_hz);
    int write_fd = rc == 0 && gpu->max_hz ? open_max_write(gpu, &st) : -1;
    close(read_fd);
    if (write_fd < 0) return -1;
    close(write_fd);
    return 0;
}

int gpu_cap_probe(struct gpu_cap *gpu)
{
    if (!gpu) return -1;
    memset(gpu, 0, sizeof *gpu);
    char path[GPU_CAP_PATH_SIZE], dir[GPU_CAP_PATH_SIZE];
    struct dirent **entries;
    int n = scandir(KTU_GPU_DEVFREQ_ROOT, &entries, NULL, alphasort), found = 0;
    for (int i = 0; i < n; i++) {
        const char *entry = entries[i]->d_name;
        if (!found && entry[0] != '.' && join(path, KTU_GPU_DEVFREQ_ROOT, entry) == 0 &&
            realpath(path, dir) && devfreq_is_gpu(entry, dir) && probe_dir(gpu, dir, "devfreq") == 0)
            found = 1;
        free(entries[i]);
    }
    if (n >= 0) free(entries);
    if (!found && realpath(KTU_GPU_KGSL_ROOT, dir) && probe_dir(gpu, dir, "kgsl") == 0) found = 1;
    if (!found) {
        memset(gpu, 0, sizeof *gpu);
        gpu->backend = "none";
    }
    gpu->state = found ? "idle" : "unavailable";
    return found ? 0 : -1;
}

struct claim {
    int phase;
    unsigned long base, owned, next;
    char context[GPU_CAP_CONTEXT_SIZE];
};

/* A ledger never supplies an I/O path. The hex key is only compared with
 * the canonical path selected by probe; dev/ino also reject a replaced node. */
#define JOURNAL_SIZE (2 * (GPU_CAP_PATH_SIZE + GPU_CAP_CONTEXT_SIZE) + 256)

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void encode(const char *s, char *encoded)
{
    static const char digits[] = "0123456789abcdef";
    if (!*s) *encoded++ = '-';
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        *encoded++ = digits[c >> 4];
        *encoded++ = digits[c & 15];
    }
    *encoded = 0;
}

static int decode(const char *s, char *out, size_t size)
{
    if (strcmp(s, "-") == 0) s++;
    while (*s) {
        int high = hex_value(s[0]), low = hex_value(s[1]);
        if (size <= 1 || high < 0 || low < 0 || !(high | low)) return -1;
        *out++ = (char)((high << 4) | low);
        s += 2;
        size--;
    }
    *out = 0;
    return 0;
}

static int valid_boot_id(const char *id)
{
    if (!id || strlen(id) != 36) return 0;
    for (size_t i = 0; i < 36; i++) {
        int dash = i == 8 || i == 13 || i == 18 || i == 23;
        char c = id[i];
        if (dash ? c != '-' : (hex_value(c) < 0 && (c < 'A' || c > 'F'))) return 0;
    }
    return 1;
}

static int valid_claim(const struct claim *c)
{
    if (c->phase == YIELDED) return !c->base && !c->owned && !c->next;
    if (!c->base || c->owned >= c->base) return 0;
    if (c->phase == OWNED) return c->owned && !c->next;
    return c->phase == INTENT && c->next && c->next <= c->base &&
           c->next != (c->owned ? c->owned : c->base);
}

static int node_key(char key[160], const struct gpu_cap *gpu, const struct stat *st)
{
    int n = snprintf(key, 160, "KTU-GPU1 %s %s %ju %ju", gpu->boot_id, gpu->backend,
                     (uintmax_t)st->st_dev, (uintmax_t)st->st_ino);
    return n < 0 || n >= 160 ? -1 : 0;
}

/* 1: verified key/record, 0: absent or stale, -1: malformed/unreadable. */
static int journal_load(const struct gpu_cap *gpu, const struct stat *st, struct claim *c)
{
    *c = (struct claim){0};
    struct stat ledger;
    int fd = open_file(gpu->ledger_path, O_RDONLY, &ledger);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    char buf[JOURNAL_SIZE], key[160], path[2 * GPU_CAP_PATH_SIZE];
    int rc = (ledger.st_uid != geteuid() || (ledger.st_mode & 022)) ? -1 :
             read_text(fd, buf, sizeof buf);
    close(fd);
    if (rc != 0 || strncmp(buf, "KTU-GPU1 ", 9) || node_key(key, gpu, st) != 0) return -1;
    char *line = strchr(buf, '\n');
    if (!line) return -1;
    *line++ = 0;
    char *values = strchr(line, '\n');
    if (!values) return -1;
    *values++ = 0;
    encode(gpu->max_path, path);
    if (strcmp(buf, key) || strcmp(line, path)) return 0;
    char *ctx = strchr(values, '\n');
    if (!ctx) return -1;
    *ctx++ = 0;
    char *end = strchr(ctx, '\n');
    if (!end || end[1]) return -1;
    *end = 0;
    const char *p = values;
    unsigned long phase;
    if (number(&p, &phase) || *p++ != ' ' || phase > YIELDED ||
        number(&p, &c->base) || *p++ != ' ' || number(&p, &c->owned) || *p++ != ' ' ||
        number(&p, &c->next) || *p || decode(ctx, c->context, sizeof c->context) != 0)
        return -1;
    c->phase = (int)phase;
    return valid_claim(c) ? 1 : -1;
}

static int journal_save(const struct gpu_cap *gpu, const struct stat *st, const struct claim *c)
{
    char dir[GPU_CAP_PATH_SIZE];
    strcpy(dir, gpu->ledger_path);
    char *slash = strrchr(dir, '/');
    if (!slash) strcpy(dir, ".");
    else slash[slash == dir ? 1 : 0] = 0;
    int parent = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0) return -1;
    int rc = -1;
    if (c->phase == NONE) {
        if (unlink(gpu->ledger_path) == 0 || errno == ENOENT) rc = fsync(parent);
    } else {
        char tmp[GPU_CAP_PATH_SIZE + sizeof ".XXXXXX"], key[160];
        char path[2 * GPU_CAP_PATH_SIZE], ctx[2 * GPU_CAP_CONTEXT_SIZE];
        snprintf(tmp, sizeof tmp, "%s.XXXXXX", gpu->ledger_path);
        int fd = mkostemp(tmp, O_CLOEXEC);
        if (fd >= 0) {
            encode(gpu->max_path, path);
            encode(c->context, ctx);
            int ok = node_key(key, gpu, st) == 0 &&
                     dprintf(fd, "%s\n%s\n%d %lu %lu %lu\n%s\n", key, path,
                             c->phase, c->base, c->owned, c->next, ctx) >= 0 && fsync(fd) == 0;
            if (close(fd) != 0) ok = 0;
            if (ok && rename(tmp, gpu->ledger_path) == 0) rc = fsync(parent);
            else unlink(tmp);
        }
    }
    close(parent);
    return rc;
}

static void cache_claim(struct gpu_cap *gpu, const struct claim *c)
{
    gpu->phase = c->phase;
    gpu->yielded = c->phase == YIELDED;
    gpu->baseline_hz = c->base;
    gpu->owned_hz = c->owned;
    gpu->proposed_hz = c->next;
    gpu->context_set = c->phase != NONE;
    strcpy(gpu->context, c->context);
}

static int commit(struct gpu_cap *gpu, const struct stat *st, const struct claim *c)
{
    if (journal_save(gpu, st, c) != 0) return -1;
    cache_claim(gpu, c);
    return 0;
}

static int read_max(const struct gpu_cap *gpu, struct stat *st, unsigned long *hz)
{
    int fd = open_file(gpu->max_path, O_RDONLY, st);
    if (fd < 0) return -1;
    int rc = max_from_fd(gpu, fd, hz);
    close(fd);
    return rc;
}

static int has_intent(const struct gpu_cap *gpu)
{
    return gpu->phase == OWNED || gpu->phase == INTENT;
}

int gpu_cap_init(struct gpu_cap *gpu, const char *ledger_path, const char *boot_id)
{
    if (!gpu) return -1;
    gpu->initialized = 0;
    gpu->ledger_path[0] = 0;
    cache_claim(gpu, &(struct claim){0});
    if (!gpu->max_path[0]) {
        gpu->state = "unsupported";
        return -1;
    }
    gpu->state = "unavailable";
    if (!ledger_path || !*ledger_path || strlen(ledger_path) >= sizeof gpu->ledger_path ||
        !valid_boot_id(boot_id)) return -1;
    strcpy(gpu->ledger_path, ledger_path);
    strcpy(gpu->boot_id, boot_id);
    struct stat st;
    struct claim c;
    int fd = open_file(gpu->max_path, O_RDONLY, &st);
    if (fd < 0) return -1;
    int rc = journal_load(gpu, &st, &c);
    close(fd);
    if (rc < 0) return -1;
    if (rc) cache_claim(gpu, &c);
    gpu->initialized = 1;
    gpu->state = has_intent(gpu) ? "pending" : gpu->yielded ? "yielded" : "idle";
    return 0;
}

static struct claim yielded(const char *context)
{
    struct claim c = {.phase = YIELDED};
    strcpy(c.context, context);
    return c;
}

/* Exact readback is the only proof of a new cap. A different non-old value
 * can be a clamped request or another writer; never adopt it as our own. */
static struct claim observed(const struct claim *before, unsigned long live, const char *context)
{
    if (before->phase == INTENT && live == before->next) {
        if (live == before->base) return (struct claim){0};
        struct claim c = *before;
        c.phase = OWNED;
        c.owned = live;
        c.next = 0;
        return c;
    }
    if (live != (before->owned ? before->owned : before->base)) return yielded(context);
    return *before;
}

static unsigned long target_for(const struct gpu_cap *gpu, unsigned long bound)
{
    for (size_t i = gpu->frequency_count; i; i--)
        if (gpu->frequencies_hz[i - 1] <= bound) return gpu->frequencies_hz[i - 1];
    return 0;
}

static ssize_t write_max(const struct gpu_cap *gpu, int fd, unsigned long value)
{
    if (is_kgsl(gpu)) {
        size_t i = 0;
        while (i < gpu->frequency_count && gpu->frequencies_hz[i] != value) ++i;
        if (i == gpu->frequency_count) { errno = EINVAL; return -1; }
        value = gpu->frequency_count - 1 - i;
    }
    char text[64];
    int len = snprintf(text, sizeof text, "%lu\n", value);
    ssize_t n;
    do { n = write(fd, text, (size_t)len); } while (n < 0 && errno == EINTR);
    return n == len ? 1 : n < 0 ? -1 : 0;
}

static int update_bound(struct gpu_cap *gpu, int enable, unsigned long bound, const char *context)
{
    if (!gpu || !gpu->initialized || !gpu->frequency_count || !context ||
        strlen(context) >= sizeof gpu->context) return -1;
    struct stat node, check;
    unsigned long live, min, after;
    struct claim old;
    gpu->state = has_intent(gpu) ? "pending" : "unavailable";
    if (read_max(gpu, &node, &live) != 0 || journal_load(gpu, &node, &old) < 0) return -1;
    cache_claim(gpu, &old);
    if (has_intent(gpu)) {
        struct claim seen = observed(&old, live, context);
        gpu->state = "pending";
        if (seen.phase == INTENT) return -1; /* may settle on the next daemon round */
        if (seen.phase != old.phase && commit(gpu, &node, &seen) != 0) return -1;
        old = seen;
    }
    if (old.phase == YIELDED) {
        if (strcmp(old.context, context) == 0) {
            gpu->state = "yielded";
            return 0;
        }
        old = (struct claim){0};
        if (commit(gpu, &node, &old) != 0) return -1;
    }

    int limit = enable && bound < gpu->frequencies_hz[gpu->frequency_count - 1];
    const char *idle = enable ? "idle" : "disabled";
    if (!limit && old.phase == NONE) {
        gpu->state = idle;
        return 0;
    }
    unsigned long thermal = 0;
    if (read_min(gpu, &min) != 0 || (limit && read_thermal(gpu, &thermal) != 0)) return -1;
    unsigned long target = limit ? target_for(gpu, bound) : 0;
    if (limit && target <= min) {
        /* A transient boost is not a release request. In particular KGSL
         * clamps min_pwrlevel writes to the existing max: equal is effective.
         * Keep exact ownership; never program a new max pinned to the floor. */
        gpu->state = !old.owned ? "floor" :
                     thermal && thermal <= live ? "yielded" :
                     live >= min && live <= target ? "active" : "pending";
        return 0;
    }
    if (limit && thermal && target >= thermal) {
        /* A stricter independent thermal ceiling already does the work. */
        idle = "yielded";
        target = 0;
    }
    unsigned long base = old.owned ? old.base : live;
    if (!target || target > base) target = base;
    if (target == live) {
        gpu->state = old.owned ? "active" : idle;
        return 0;
    }
    /* A restore can equal the floor: KGSL only clamps requests below it. */
    if (target < min || (target == min && target < live)) {
        gpu->state = old.owned ? "pending" : "floor";
        return old.owned ? -1 : 0;
    }

    int fd = open_max_write(gpu, &node);
    if (fd < 0) return -1;
    struct claim intent = {.phase = INTENT, .base = base, .owned = old.owned, .next = target};
    strcpy(intent.context, context);
    if (commit(gpu, &node, &intent) != 0) {
        close(fd);
        return -1;
    }
    gpu->state = "pending";
    /* sysfs has no compare-and-swap. Recheck after syncing the intent, and
     * write on the already-open fd so a replacement cannot redirect it. */
    int floor_ok = read_min(gpu, &min) == 0 &&
                   (target > min || (target == min && target == base));
    if (floor_ok && target < base)
        floor_ok = read_thermal(gpu, &thermal) == 0 && (!thermal || target < thermal);
    int seen = read_max(gpu, &check, &after) == 0 && same_node(&check, &node);
    if (!floor_ok || !seen || after != live) {
        close(fd);
        if (seen && after != live) old = yielded(context);
        if (commit(gpu, &node, &old) != 0) return -1;
        gpu->state = old.phase == YIELDED ? "yielded" : old.owned ? "pending" : "unavailable";
        return old.phase == YIELDED ? 0 : -1;
    }

    ssize_t written = write_max(gpu, fd, target);
    if (close(fd) != 0 && written == 1) written = 0;
    if (read_max(gpu, &check, &after) != 0 || !same_node(&check, &node)) return -1;
    struct claim applied = observed(&intent, after, context);
    if (applied.phase == INTENT) {
        /* KGSL updates max_pwrlevel synchronously; a floor racing the store
         * can clamp it to the unchanged old level. Do not strand the intent.
         * An accepted devfreq write may still be awaiting QoS readback. */
        if (written < 0 || (written == 1 && is_kgsl(gpu)))
            (void)commit(gpu, &node, &old);
        return -1;
    }
    if (commit(gpu, &node, &applied) != 0) return -1;
    gpu->state = applied.phase == YIELDED ? "yielded" : applied.owned ? "active" : idle;
    return after == target && written == 1 ? 1 : -1;
}

int gpu_cap_update_hz(struct gpu_cap *gpu, int enable, unsigned long hz, const char *context)
{
    if (enable && !hz) return -1; /* callers must resolve fallbacks explicitly */
    return update_bound(gpu, enable, hz, context);
}

int gpu_cap_update(struct gpu_cap *gpu, int enable, int pct, const char *context)
{
    unsigned long bound = 0;
    if (enable) {
        if (!gpu || !gpu->initialized || !gpu->frequency_count || pct < 1 || pct > 100) return -1;
        unsigned long top = gpu->frequencies_hz[gpu->frequency_count - 1];
        /* Split the multiply to avoid overflowing unsigned long. */
        bound = top / 100 * (unsigned long)pct + top % 100 * (unsigned long)pct / 100;
    }
    return update_bound(gpu, enable, bound, context);
}

struct gpu_cap_reading gpu_cap_read(const struct gpu_cap *gpu)
{
    struct gpu_cap_reading r = {.state = "unsupported"};
    if (!gpu || !gpu->max_path[0]) return r;
    r.state = gpu->state ? gpu->state : "unavailable";
    if (gpu->current_path[0]) (void)read_value(gpu->current_path, &r.current_hz);
    struct stat st;
    if (read_max(gpu, &st, &r.cap_hz) != 0) {
        r.state = has_intent(gpu) ? "pending" : "unavailable";
        return r;
    }
    const unsigned long requested = r.cap_hz;
    unsigned long thermal;
    if (read_thermal(gpu, &thermal) != 0) {
        r.cap_hz = 0;
        r.state = has_intent(gpu) ? "pending" : "unavailable";
        return r;
    }
    if (thermal && thermal < r.cap_hz) r.cap_hz = thermal;
    if (r.state && strcmp(r.state, "active") == 0) {
        struct claim c;
        unsigned long min;
        int rc = journal_load(gpu, &st, &c);
        if (rc != 1 || c.phase != OWNED || c.owned != gpu->owned_hz)
            r.state = "unavailable";
        else if (requested != c.owned || (thermal && thermal <= requested)) r.state = "yielded";
        else if (read_min(gpu, &min) != 0 || requested < min) r.state = "pending";
    }
    return r;
}
