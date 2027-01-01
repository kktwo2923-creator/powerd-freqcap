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
    if (gpu->clock_axis) {
        for (size_t i = 0; i < gpu->frequency_count; ++i)
            if (gpu->frequencies_hz[i] == *hz) return 0;
        errno = ERANGE;
        return -1;
    }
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
    /* Default to the independent performance vote. Only validated devices
     * may explicitly opt into the shared visible clock axis after init. */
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

static int gpu_failure(struct gpu_cap *gpu, const char *reason, int error)
{
    gpu->reason = reason;
    gpu->io_error = error;
    return -1;
}

static unsigned long percent_bound(const struct gpu_cap *gpu, int pct)
{
    if (!gpu || !gpu->frequency_count || pct < 1 || pct > 100) return 0;
    unsigned long top = gpu->frequencies_hz[gpu->frequency_count - 1];
    return top / 100 * (unsigned long)pct + top % 100 * (unsigned long)pct / 100;
}

unsigned long gpu_cap_pct_opp(const struct gpu_cap *gpu, int pct)
{
    unsigned long bound = percent_bound(gpu, pct);
    return bound ? target_for(gpu, bound) : 0;
}

static ssize_t write_max(const struct gpu_cap *gpu, int fd, unsigned long value)
{
    if (is_kgsl(gpu) && !gpu->clock_axis) {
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

/* Firmware reports the aggregate after processing votes, not necessarily
 * during the store itself. Ignore absent, malformed and non-OPP reports. */
static unsigned long read_gmu(const struct gpu_cap *gpu)
{
    unsigned long hz;
    if (!is_kgsl(gpu) || read_value(KTU_GPU_KGSL_ROOT "/gmu/dcvs/aggregated_max_gpuclk", &hz) ||
        !hz || target_for(gpu, hz) != hz) return 0;
    return hz;
}

/* On the validated SM8850 driver max_gpuclk is the Hz alias of the
 * kernel GPU maximum and thermal_pwrlevel. Write only the Hz alias.
 * max_pwrlevel remains a separate, read-only vote in this mode. */
static int read_clock_peer(const struct gpu_cap *gpu, unsigned long *hz)
{
    unsigned long index;
    return read_value(gpu->peer_path, &index) == 0 ? level_hz(gpu, index, hz) : -1;
}

static int clock_aliases(const struct gpu_cap *gpu, unsigned long hz)
{
    unsigned long mhz, sys, thermal;
    return hz && hz % 1000000UL == 0 && target_for(gpu, hz) == hz &&
           !read_value(KTU_GPU_KGSL_ROOT "/max_clock_mhz", &mhz) && mhz == hz/1000000UL &&
           !read_value(KTU_GPU_SYSFS_ROOT "/kernel/gpu/gpu_max_clock", &sys) && sys == mhz &&
           !read_thermal(gpu, &thermal) && thermal == hz;
}

int gpu_cap_select_visible(struct gpu_cap *gpu)
{
    if (!gpu || !gpu->initialized) return -1;
    if (gpu->clock_axis) return 1;
    if (!is_kgsl(gpu) || gpu->phase != NONE) return 0;
    char path[GPU_CAP_PATH_SIZE];
    if (!realpath(KTU_GPU_KGSL_ROOT "/max_gpuclk", path)) return 0;
    /* Resolve only the KGSL directory symlink, never follow a leaf alias. */
    const char *tail = strrchr(gpu->max_path, '/');
    size_t prefix = tail ? (size_t)(tail - gpu->max_path) : 0;
    if (!prefix || strncmp(path, gpu->max_path, prefix) || strcmp(path+prefix, "/max_gpuclk")) return 0;
    struct stat st;
    int fd = open_file(path, O_RDONLY, &st);
    if (fd < 0) return 0;
    unsigned long hz = 0;
    int ok = !value_from_fd(fd, &hz) && (st.st_mode & 0222);
    close(fd);
    strcpy(gpu->peer_path, gpu->max_path);
    strcpy(gpu->max_path, path);
    struct claim c;
    int found = journal_load(gpu, &st, &c);
    if (found < 0) return -1;
    if (!found && (!ok || !read_gmu(gpu) || !clock_aliases(gpu, hz))) {
        strcpy(gpu->max_path, gpu->peer_path);
        gpu->peer_path[0] = 0;
        return 0;
    }
    /* Even a temporarily unavailable GMU must not orphan an existing vote. */
    if (found) {
        cache_claim(gpu, &c);
        gpu->state = has_intent(gpu) ? "pending" : "yielded";
    }
    gpu->clock_axis = 1;
    gpu->max_hz = hz;
    return 1;
}

/* KGSL clamps a max only BELOW its minimum. Tighten an already owned
 * GMU-backed cap to an equal temporary floor; never establish a new claim
 * there, pin the hardware bottom, or modify the minimum/thermal vote. */
static int can_meet_floor(const struct gpu_cap *gpu, unsigned long target,
                          unsigned long min, unsigned long live, unsigned long thermal)
{
    return target == min && target > gpu->frequencies_hz[0] && target < live &&
           target < thermal && read_gmu(gpu) == live;
}

static int update_bound(struct gpu_cap *gpu, int enable, unsigned long bound, const char *context)
{
    if (!gpu || !gpu->initialized || !gpu->frequency_count || !context ||
        strlen(context) >= sizeof gpu->context) return -1;
    struct stat node, check;
    unsigned long live, min, after;
    struct claim old;
    gpu->state = has_intent(gpu) ? "pending" : "unavailable";
    gpu->reason = "none";
    gpu->io_error = 0;
    gpu->target_hz = enable ? target_for(gpu, bound) : 0;
    errno = 0;
    if (read_max(gpu, &node, &live) != 0) return gpu_failure(gpu, "read_max", errno);
    if (journal_load(gpu, &node, &old) < 0) return gpu_failure(gpu, "ledger_read", errno);
    cache_claim(gpu, &old);
    const int clock = gpu->clock_axis;
    unsigned long peer = 0;
    if (clock) {
        if (!clock_aliases(gpu, live) || read_clock_peer(gpu, &peer))
            return gpu_failure(gpu, "clock_snapshot", errno);
        /* An independent cooling vote can mask our request. Do not raise
         * the shared value or lose our receipt while it is masked. */
        if (old.owned && live < old.owned && live != old.next) {
            gpu->state = "yielded";
            gpu->reason = "clock_masked";
            return enable ? 0 : -1;
        }
        /* A changed request above our old vote is not ours to restore.
         * Re-evaluate only from an unmasked baseline, never from a transient
         * cooling cap. The independent power-level axis remains untouched. */
        if (old.owned && live > old.owned && old.next != live &&
            live != gpu->frequencies_hz[gpu->frequency_count - 1]) {
            struct claim foreign = yielded(context);
            if (commit(gpu, &node, &foreign)) return gpu_failure(gpu, "ledger_commit", errno);
            gpu->state = "yielded";
            gpu->reason = "external";
            return 0;
        }
    }
    if (has_intent(gpu)) {
        struct claim seen = observed(&old, live, context);
        gpu->state = "pending";
        if (seen.phase == INTENT) {
            /* devfreq can still be settling. On synchronous KGSL a stale
             * intent with the old value could also mean another writer took
             * it back while we were down. Never restore upward on that guess. */
            if (!is_kgsl(gpu)) return gpu_failure(gpu, "await_readback", 0);
            seen = yielded(context);
        }
        if (seen.phase != old.phase && commit(gpu, &node, &seen) != 0)
            return gpu_failure(gpu, "ledger_commit", errno);
        old = seen;
    }
    if (old.phase == YIELDED) {
        /* Only a fully released aggregate permits a new visible request.
         * Never treat a transient thermal cap as a baseline to restore. */
        int free_clock = clock && live == gpu->frequencies_hz[gpu->frequency_count-1];
        if (!free_clock && strcmp(old.context, context) == 0) {
            gpu->state = "yielded";
            gpu->reason = "external";
            return 0;
        }
        old = (struct claim){0};
        if (commit(gpu, &node, &old) != 0) return gpu_failure(gpu, "ledger_clear", errno);
    }

    int limit = enable && bound < gpu->frequencies_hz[gpu->frequency_count - 1];
    const char *idle = enable ? "idle" : "disabled";
    if (!limit && old.phase == NONE) {
        gpu->state = idle;
        return 0;
    }
    unsigned long thermal = 0;
    errno = 0;
    if (read_min(gpu, &min) != 0) return gpu_failure(gpu, "read_floor", errno);
    if (limit && read_thermal(gpu, &thermal) != 0) return gpu_failure(gpu, "read_thermal", errno);
    unsigned long target = limit ? gpu->target_hz : 0;
    /* A max_gpuclk request is NOT clamped by min_pwrlevel. A temporary
     * system Boost above the new cap must not block the Max write. The
     * firmware and current clock, not Min, confirm that it actually worked. */
    int meet = !clock && limit && old.owned && can_meet_floor(gpu, target, min, live, thermal);
    if (clock && limit && !target) {
        gpu->state = old.owned ? "pending" : "floor";
        gpu->reason = "no_opp";
        return 0;
    }
    if (!clock && limit && target <= min && !meet) {
        gpu->state = !old.owned ? "floor" :
                     thermal && thermal <= live ? "yielded" :
                     live >= min && live <= target ? "active" : "pending";
        if (strcmp(gpu->state, "active")) {
            gpu->reason = !target ? "no_opp" : !strcmp(gpu->state, "yielded") ? "thermal" :
                          target < min ? "floor_above" : "floor_equal";
        }
        return 0;
    }
    if (!clock && limit && thermal && target >= thermal) {
        /* A stricter independent thermal ceiling already does the work. */
        gpu->reason = "thermal";
        idle = "yielded";
        target = 0;
    }
    unsigned long base = old.owned ? old.base : live;
    if (!target || target > base) target = base;
    if (target == live) {
        gpu->state = old.owned ? "active" : idle;
        return 0;
    }
    if (clock) {
        if (target_for(gpu, target) != target || target > UINT_MAX ||
            (old.owned && old.base != gpu->frequencies_hz[gpu->frequency_count-1]))
            return gpu_failure(gpu, "invalid_clock", ERANGE);
        if (!old.owned && live != gpu->frequencies_hz[gpu->frequency_count-1]) {
            gpu->state = "pending";
            gpu->reason = "clock_baseline";
            return 0;
        }
        /* No reason to claim a second vote if the independent maximum is
         * already at or below our target. It is never ours to relax. */
        if (!old.owned && peer <= target) {
            gpu->state = "yielded";
            gpu->reason = "independent";
            return 0;
        }
    }
    /* Only the power level and devfreq backends are floor constrained. */
    if (!clock && (target < min || (target == min && target < live && !meet))) {
        gpu->state = old.owned ? "pending" : "floor";
        gpu->reason = "restore_floor";
        return old.owned ? -1 : 0;
    }

    errno = 0;
    int fd = open_max_write(gpu, &node);
    if (fd < 0) return gpu_failure(gpu, "open_max", errno);
    struct claim intent = {.phase = INTENT, .base = base, .owned = old.owned, .next = target};
    strcpy(intent.context, context);
    if (commit(gpu, &node, &intent) != 0) {
        int error = errno;
        close(fd);
        return gpu_failure(gpu, "ledger_write", error);
    }
    gpu->state = "pending";
    /* sysfs has no compare-and-swap. Recheck after syncing the intent, and
     * write on the already-open fd so a replacement cannot redirect it. */
    errno = 0;
    unsigned long peer_now = 0;
    int floor_ok = read_min(gpu, &min) == 0 &&
                   (clock || target > min || (target == min && target == base) ||
                    (meet && can_meet_floor(gpu, target, min, live, thermal)));
    if (floor_ok && clock)
        floor_ok = clock_aliases(gpu, live) && !read_clock_peer(gpu, &peer_now) && peer_now == peer;
    else if (floor_ok && target < base)
        floor_ok = read_thermal(gpu, &thermal) == 0 && (!thermal || target < thermal);
    int seen = read_max(gpu, &check, &after) == 0 && same_node(&check, &node);
    if (!floor_ok || !seen || after != live) {
        int error = errno;
        close(fd);
        if (seen && after != live) old = yielded(context);
        if (commit(gpu, &node, &old) != 0) return gpu_failure(gpu, "ledger_revert", errno);
        gpu->state = old.phase == YIELDED ? "yielded" : old.owned ? "pending" : "unavailable";
        if (old.phase == YIELDED) { gpu->reason = "external"; return 0; }
        return gpu_failure(gpu, seen ? "bounds_changed" : "node_changed", error);
    }

    ssize_t written = write_max(gpu, fd, target);
    int error = written < 0 ? errno : written == 0 ? EIO : 0;
    if (close(fd) != 0 && written == 1) { written = 0; error = errno; }
    errno = 0;
    if (read_max(gpu, &check, &after) != 0 || !same_node(&check, &node))
        return gpu_failure(gpu, "readback", error ? error : errno);
    struct claim applied = observed(&intent, after, context);
    if (written != 1 && after != live) {
        /* A failed write and a matching read do not prove ownership. */
        applied = yielded(context);
        if (commit(gpu, &node, &applied) != 0) return gpu_failure(gpu, "ledger_revert", errno);
        gpu->state = "yielded";
        return gpu_failure(gpu, "write_unconfirmed", error);
    }
    if (applied.phase == INTENT) {
        if ((written < 0 || is_kgsl(gpu)) && commit(gpu, &node, &old) != 0)
            return gpu_failure(gpu, "ledger_revert", errno);
        return gpu_failure(gpu, error ? "write_max" : is_kgsl(gpu) ? "clamped" : "await_readback", error);
    }
    if (commit(gpu, &node, &applied) != 0) return gpu_failure(gpu, "ledger_commit", errno);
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
        bound = percent_bound(gpu, pct);
    }
    return update_bound(gpu, enable, bound, context);
}

struct gpu_cap_reading gpu_cap_read(const struct gpu_cap *gpu)
{
    struct gpu_cap_reading r = {.state = "unsupported", .reason = "none"};
    if (!gpu || !gpu->max_path[0]) return r;
    r.state = gpu->state ? gpu->state : "unavailable";
    if (gpu->reason) r.reason = gpu->reason;
    r.io_error = gpu->io_error;
    if (gpu->current_path[0]) (void)read_value(gpu->current_path, &r.current_hz);
    struct stat st;
    errno = 0;
    if (read_max(gpu, &st, &r.node_hz) != 0 || read_thermal(gpu, &r.thermal_hz) != 0) {
        r.state = has_intent(gpu) ? "pending" : "unavailable";
        r.reason = r.node_hz ? "read_thermal" : "read_max";
        r.io_error = errno;
        return r;
    }
    r.cap_hz = r.thermal_hz && r.thermal_hz < r.node_hz ? r.thermal_hz : r.node_hz;
    r.gmu_hz = read_gmu(gpu);
    if (gpu->clock_axis) {
        if (read_clock_peer(gpu, &r.peer_hz) || !clock_aliases(gpu, r.node_hz)) {
            r.state = "pending"; r.reason = "clock_snapshot"; r.cap_hz = 0;
            return r;
        }
        if (r.peer_hz < r.cap_hz) r.cap_hz = r.peer_hz;
    }
    if (r.gmu_hz) {
        r.cap_hz = r.gmu_hz;
        if (r.thermal_hz && r.cap_hz > r.thermal_hz) {
            r.cap_hz = r.thermal_hz;
            if (!strcmp(r.state, "yielded")) r.reason = "thermal_gmu_lag";
        }
    }
    errno = 0;
    int floor_ok = read_min(gpu, &r.min_hz) == 0;
    int floor_error = errno;
    if (!floor_ok) r.min_hz = 0;
    if (!strcmp(r.state, "active")) {
        struct claim c;
        int rc = journal_load(gpu, &st, &c);
        if (rc != 1 || c.phase != OWNED || c.owned != gpu->owned_hz) {
            r.state = "unavailable"; r.reason = "ledger_changed";
        } else if (r.node_hz != c.owned || (!gpu->clock_axis && r.thermal_hz && r.thermal_hz <= r.node_hz)) {
            r.state = "yielded"; r.reason = r.node_hz != c.owned ? "external" : "thermal";
        } else if (gpu->clock_axis && !r.gmu_hz) {
            r.state = "pending"; r.reason = "gmu_missing";
        } else if (!floor_ok || (!gpu->clock_axis && r.node_hz < r.min_hz)) {
            r.state = "pending"; r.reason = floor_ok ? "floor_above" : "read_floor";
            if (!floor_ok) r.io_error = floor_error;
        } else if (r.gmu_hz > r.node_hz) {
            r.state = "pending"; r.reason = "gmu_settling";
        } else if (r.gmu_hz && r.current_hz > r.node_hz) {
            r.state = "pending"; r.reason = "clock_above";
        }
    }
    return r;
}
