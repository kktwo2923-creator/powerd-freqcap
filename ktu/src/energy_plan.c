/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "energy_plan.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/magic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#define DIR_FLAGS (O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC)

int em_open_root(void)
{
#ifdef KTU_FIXTURE_EM_ROOT
    /* Compile-time virtual tree for tests. Never a runtime path override. */
    return open(KTU_FIXTURE_EM_ROOT, DIR_FLAGS);
#else
    FILE *mounts = fopen("/proc/self/mounts", "re");
    if (!mounts) return -1;
    int root = -1;
    char line[4096];
    while (fgets(line, sizeof line, mounts)) {
        if (!strchr(line, '\n')) {
            int c;
            while ((c = fgetc(mounts)) != EOF && c != '\n') {}
            continue;
        }
        char *next = NULL;
        if (!strtok_r(line, " ", &next)) continue;
        char *path = strtok_r(NULL, " ", &next), *type = strtok_r(NULL, " ", &next);
        if (!path || !type || strcmp(type, "debugfs") || *path != '/' || strchr(path, '\\')) continue;
        int fd = open(path, DIR_FLAGS);
        if (fd < 0) continue;
        struct statfs st;
        if (fstatfs(fd, &st) == 0 && st.f_type == DEBUGFS_MAGIC)
            root = openat(fd, "energy_model", DIR_FLAGS);
        close(fd);
        if (root < 0) continue;
        if (fstatfs(root, &st) == 0 && st.f_type == DEBUGFS_MAGIC) break;
        close(root);
        root = -1;
    }
    fclose(mounts);
    return root;
#endif
}

/* Never trust the first token of a partial or multi-line read. */
static bool line_at(int dir, const char *file, char *dst, size_t size)
{
    int fd = openat(dir, file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode);
    size_t used = 0;
    while (ok && used < size) {
        ssize_t n = read(fd, dst + used, size - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = n == 0; break; }
        used += (size_t)n;
    }
    close(fd);
    if (!ok || !used || used == size || memchr(dst, 0, used) || dst[used - 1] != '\n') return false;
    dst[--used] = 0;
    return used && !strchr(dst, '\n');
}

static bool unsigned_at(int dir, const char *name, unsigned int hi, uint32_t *out)
{
    char buf[32], *end;
    if (!line_at(dir, name, buf, sizeof buf) || buf[0] < '0' || buf[0] > '9') return false;
    errno = 0;
    unsigned long x = strtoul(buf, &end, 10);
    if (errno || *end || x > hi) return false;
    *out = (uint32_t)x;
    return true;
}

/* sysfs uses space-separated numbers; EM uses a cpulist (e.g. 0-3,5). */
static uint64_t cpu_mask(const char *p, bool list)
{
    uint64_t result = 0;
    const char sep = list ? ',' : ' ';
    while (*p) {
        char *end;
        if (*p < '0' || *p > '9') return 0;
        unsigned long lo = strtoul(p, &end, 10), hi = lo;
        if (list && *end == '-') {
            if (end[1] < '0' || end[1] > '9') return 0;
            hi = strtoul(end + 1, &end, 10);
        }
        if (hi >= 64 || lo > hi) return 0;
        for (unsigned long i = lo; i <= hi; ++i) {
            uint64_t bit = UINT64_C(1) << i;
            if (bit & result) return 0;
            result |= bit;
        }
        if (!*end) break;
        if (*end != sep || !end[1]) return 0;
        p = end + 1;
    }
    return result;
}

/* Only a real ENOENT can select an older layout. A broken file, link or
 * access denial is never evidence of a different ABI. */
static int presence(int fd, const char *name)
{
    struct stat st;
    if (!fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW)) return S_ISREG(st.st_mode) ? 1 : -1;
    return errno == ENOENT ? 0 : -1;
}

static uint64_t matching_domain(int pd, int policy, int id, bool *mw)
{
    char buf[256];
    int flags = presence(pd, "flags"), units = presence(pd, "units");
    if (flags == 1 && units == 0) {
        if (!line_at(pd, "flags", buf, sizeof buf) ||
            (strcmp(buf, "0x1") && strcmp(buf, "0x3"))) return 0;
        *mw = false;
    } else if (flags == 0 && units == 1) {
        if (!line_at(pd, "units", buf, sizeof buf) || strcmp(buf, "milliWatts")) return 0;
        *mw = true;
    } else return 0;
    if (!line_at(pd, "cpus", buf, sizeof buf)) return 0;
    uint64_t mask = cpu_mask(buf, true);
    if (!(mask & (UINT64_C(1) << id)) || !line_at(policy, "related_cpus", buf, sizeof buf) ||
        mask != cpu_mask(buf, false)) return 0;
    return mask;
}

static int open_policy(const char *cpu_root, int id)
{
    if (!cpu_root || !*cpu_root || id < 0 || id >= 64) return -1;
    char path[PATH_MAX];
    int len = snprintf(path, sizeof path, "%s/cpufreq/policy%d", cpu_root, id);
    if (len <= 0 || (size_t)len >= sizeof path) return -1;
    return open(path, DIR_FLAGS);
}

static bool sorted_opps(const unsigned long *f, int n)
{
    if (!f || n < 2 || n > EM_MAX_POINTS) return false;
    for (int i = 0; i < n; ++i)
        if (f[i] < 10000 || f[i] > 10000000 || (i && f[i - 1] >= f[i])) return false;
    return true;
}

/* Cross-check the complete, unique, regular OPP set against the original
 * sysfs node. Never fill a missing point from boost or cpuinfo_max_freq. */
static bool matching_table(int policy, const unsigned long *f, int n, unsigned long top)
{
    char buf[2048];
    if (!sorted_opps(f, n) || f[n - 1] != top ||
        !line_at(policy, "scaling_available_frequencies", buf, sizeof buf)) return false;
    int count = 0;
    bool seen[EM_MAX_POINTS] = {false};
    char *rest = NULL;
    for (char *p = strtok_r(buf, " \t", &rest); p; p = strtok_r(NULL, " \t", &rest)) {
        if (*p < '0' || *p > '9') return false;
        char *end;
        unsigned long v = strtoul(p, &end, 10);
        int i = 0;
        while (i < n && f[i] != v) ++i;
        if (*end || i == n || seen[i]) return false;
        seen[i] = true;
        ++count;
    }
    return count == n;
}

bool em_regular_verified(const char *cpu_root, int id, const unsigned long *frequencies,
                         int n, unsigned long maximum)
{
    int policy = open_policy(cpu_root, id);
    if (policy < 0) return false;
    bool ok = matching_table(policy, frequencies, n, maximum);
    close(policy);
    return ok;
}

unsigned long em_compat_suggest(const unsigned long *freqs, int n, unsigned long base,
                                enum smart_state state)
{
    if (state != SMART_LIGHT_IDLE || !sorted_opps(freqs, n)) return base;
    for (int i = 1; i < n; ++i) {
        if (freqs[i] != base) continue;
        unsigned long lower = freqs[i - 1];
        return base - lower <= base / 10 ? lower : base;
    }
    return base;
}

/* EM maximum can include boost states excluded by cpufreq. Check all of
 * them when inferring units, performance and non-adjacent dominance. */
static int enumerate(int pd, unsigned long *freq)
{
    int copy = openat(pd, ".", DIR_FLAGS);
    if (copy < 0) return -1;
    DIR *dir = fdopendir(copy);
    if (!dir) { close(copy); return -1; }
    int n = 0, budget = EM_MAX_STATES + 16;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) { if (errno) n = -1; break; }
        if (--budget < 0) { n = -1; break; }
        if (strncmp(e->d_name, "ps:", 3)) continue;
        char *s = e->d_name + 3, *end;
        unsigned long f = strtoul(s, &end, 10);
        if (*s < '1' || *s > '9' || *end || errno || n == EM_MAX_STATES ||
            f < 10000 || f > 10000000) { n = -1; break; }
        int pos = n;
        while (pos && freq[pos - 1] > f) { freq[pos] = freq[pos - 1]; --pos; }
        if (pos && freq[pos - 1] == f) { n = -1; break; }
        freq[pos] = f;
        ++n;
    }
    closedir(dir);
    return n;
}

static uint32_t capacity_for(const char *cpu_root, uint64_t mask)
{
    uint32_t scale = 0;
    int root = open(cpu_root, DIR_FLAGS);
    if (root < 0) return 0;
    for (int i = 0; mask; ++i, mask >>= 1) {
        if (!(mask & 1)) continue;
        char path[32];
        snprintf(path, sizeof path, "cpu%d", i);
        int cpu = openat(root, path, DIR_FLAGS);
        uint32_t value;
        bool ok = cpu >= 0 && unsigned_at(cpu, "cpu_capacity", 1024, &value) && value;
        if (cpu >= 0) close(cpu);
        if (!ok || (scale && value != scale)) { scale = 0; break; }
        scale = value;
    }
    close(root);
    return scale;
}

static enum em_abi layout(int ps, bool mw)
{
    int perf = presence(ps, "performance"), skip = presence(ps, "inefficient");
    if (mw) return !perf && !skip ? EM_ABI_LEGACY : EM_ABI_UNKNOWN;
    if (skip != 1) return EM_ABI_UNKNOWN;
    return perf == 1 ? EM_ABI_MODERN : perf == 0 ? EM_ABI_61 : EM_ABI_UNKNOWN;
}

static bool get_point(int ps, unsigned long f, const struct em_curve *c, struct em_point *out)
{
    bool mw = c->abi == EM_ABI_LEGACY;
    char cost[32], *end;
    uint32_t khz, raw_power;
    if (!unsigned_at(ps, "frequency", 10000000, &khz) || khz != f ||
        !unsigned_at(ps, "power", mw ? 65535 : 64000000, &raw_power) || !raw_power ||
        !line_at(ps, "cost", cost, sizeof cost) || cost[0] < '0' || cost[0] > '9') return false;
    out->uw = raw_power;
    errno = 0;
    out->cost = strtoull(cost, &end, 10);
    if (errno || *end || !out->cost) return false;
    out->khz = f;
    if (!mw && !unsigned_at(ps, "inefficient", 1, &out->skip)) return false;
    if (c->abi == EM_ABI_MODERN) {
        return unsigned_at(ps, "performance", 1024, &out->perf) && out->perf &&
               out->cost == out->uw * 10u / out->perf;
    }
    /* Pre-capacity ABIs on arm64: milliWatts * 1000 (5.x), uW (6.1).
     * Keep the actual native cost. Fmax * power <= 6.554e14, uint64_t. */
    if (mw) out->uw *= 1000;
    out->perf = (uint32_t)((uint64_t)c->capacity_scale * f / c->em_max_khz);
    return out->perf && out->cost == c->em_max_khz * out->uw / f;
}

/* Same-cluster utility: maximize w*capacity/capacity_max - power/power_max.
 * Signed products <= 250*1024*65535000. No floats, no cross-cluster scores. */
static const int weight[EM_TIERS] = {55, 100, 150, 250};
static int64_t utility(const struct em_point *p, const struct em_point *top, enum em_tier tier)
{
    return (int64_t)weight[tier] * p->perf * top->uw - (int64_t)100 * p->uw * top->perf;
}

static bool fit(struct em_curve *c, int n)
{
    const struct em_point *top = &c->point[n - 1];
    if (top->skip) return false;
    for (int i = 0; i < n; ++i) {
        const struct em_point *p = &c->point[i];
        if (i) {
            const struct em_point *prev = p - 1;
            if (p->perf <= prev->perf || p->uw < prev->uw) return false;
            /* Integer mW can hide a power step. The lower OPP must already
             * be dominated in the full table and lose to this neighbor. */
            if (p->uw == prev->uw &&
                (c->abi != EM_ABI_LEGACY || !prev->skip || p->cost >= prev->cost)) return false;
        }
        if (!p->skip) ++c->usable;
    }
    if (c->usable < EM_TIERS) return false;
    for (int t = 0; t < EM_TIERS; ++t) {
        int64_t best = INT64_MIN;
        for (int i = 0; i < n; ++i) {
            const struct em_point *p = &c->point[i];
            if (p->skip) continue;
            int64_t score = utility(p, top, t);
            if (score > best) {
                best = score;
                c->reference[t] = p->khz;
            }
        }
    }
    c->count = n;
    return true;
}

static bool read_domain(struct em_curve *c, int pd, int policy, const char *cpu_root,
                        int id, uint64_t mask, bool mw, const unsigned long *regular, int n)
{
    unsigned long freq[EM_MAX_STATES], again[EM_MAX_STATES];
    int states = enumerate(pd, freq);
    if (states < n) return false;
    c->em_max_khz = freq[states - 1];
    uint64_t min_cost = UINT64_MAX;
    int pos = n;
    for (int i = states - 1; i >= 0; --i) {
        char dir[48];
        snprintf(dir, sizeof dir, "ps:%lu", freq[i]);
        int ps = openat(pd, dir, DIR_FLAGS);
        if (ps < 0) return false;
        enum em_abi type = layout(ps, mw);
        if (i == states - 1) {
            c->abi = type;
            if (type == EM_ABI_LEGACY || type == EM_ABI_61) {
                c->capacity_source = EM_CAP_CPU_CAPACITY;
                c->capacity_scale = capacity_for(cpu_root, mask);
            }
        }
        struct em_point point = {0};
        bool ok = type != EM_ABI_UNKNOWN && type == c->abi && get_point(ps, freq[i], c, &point);
        close(ps);
        if (!ok) return false;
        /* 5.x exposes no skip flag. Kernel 6.1 still has that flag; require
         * agreement instead of silently replacing data from an OEM fork. */
        if (type == EM_ABI_LEGACY) point.skip = point.cost >= min_cost;
        if (type == EM_ABI_61 && point.skip != (point.cost >= min_cost)) return false;
        if (point.cost < min_cost) min_cost = point.cost;
        if (pos && regular[pos - 1] == freq[i]) c->point[--pos] = point;
        else if (pos && regular[pos - 1] > freq[i]) return false;
        /* Extra EM states outside the available set never become targets. */
    }
    bool mw_after;
    if (pos || enumerate(pd, again) != states || memcmp(freq, again, (size_t)states * sizeof *freq) ||
        matching_domain(pd, policy, id, &mw_after) != mask || mw_after != mw ||
        (c->capacity_scale && c->capacity_scale != capacity_for(cpu_root, mask))) return false;
    return matching_table(policy, regular, n, regular[n - 1]) && fit(c, n);
}

void em_load(struct em_curve *c, int root, const char *cpu_root, int id,
             const unsigned long *frequencies, int n, unsigned long maximum)
{
    *c = (struct em_curve){0};
    if (root < 0 || n < EM_TIERS || n > EM_MAX_POINTS) return;
    int policy = open_policy(cpu_root, id);
    if (policy < 0) return;
    char path[32];
    snprintf(path, sizeof path, "cpu%d", id);
    int pd = openat(root, path, DIR_FLAGS);
    enum em_result result = EM_MISSING;
    if (pd >= 0) {
        bool mw = false;
        uint64_t mask = matching_domain(pd, policy, id, &mw);
        if (!mask) result = EM_BAD_DOMAIN;
        else if (!matching_table(policy, frequencies, n, maximum)) result = EM_BAD_TABLE;
        else if (read_domain(c, pd, policy, cpu_root, id, mask, mw, frequencies, n))
            result = EM_READY;
        else result = EM_BAD_POINT;
        close(pd);
    }
    close(policy);
    if (result != EM_READY) *c = (struct em_curve){0};
    c->status = result;
}

const char *em_mode_name(enum em_mode mode)
{
    switch (mode) {
    case EM_AUTO: return "auto";
    case EM_COMPAT: return "compat";
    case EM_APPLY: return "apply";
    case EM_OBSERVE: return "observe";
    default: return "off";
    }
}

const char *em_abi_name(enum em_abi abi)
{
    switch (abi) {
    case EM_ABI_MODERN: return "capacity_uw";
    case EM_ABI_61: return "freq_uw";
    case EM_ABI_LEGACY: return "freq_mw";
    default: return "none";
    }
}

void em_print_policy(const struct em_curve *c, int id)
{
    static const char *const reason[] = {"missing", "frequency_table", "domain", "curve", "ready"};
    bool ready = c->status == EM_READY;
    printf("{\"pol\":\"policy%d\",\"status\":\"%s\",\"regular\":%d,\"usable\":%d,"
           "\"abi\":\"%s\",\"capacity_source\":\"%s\",\"inefficient_source\":\"%s\","
           "\"cost_basis\":\"%s\",\"em_max_khz\":%" PRIu64 ",\"reference_khz\":",
           id, reason[c->status], c->count, c->usable, em_abi_name(c->abi),
           !ready ? "none" : c->capacity_source == EM_CAP_NATIVE ? "kernel" : "cpu_capacity_scaled",
           !ready ? "none" : c->abi == EM_ABI_LEGACY ? "computed" : "kernel",
           !ready ? "none" : c->abi == EM_ABI_MODERN ? "10uw_per_capacity" : "power_times_fmax_over_frequency",
           c->em_max_khz);
    if (c->status != EM_READY) { fputs("null,\"points\":[]}", stdout); return; }
    printf("{\"eco\":%lu,\"balanced\":%lu,\"performance\":%lu,\"fast\":%lu},\"points\":[",
           c->reference[EM_ECO], c->reference[EM_BALANCED], c->reference[EM_PERF], c->reference[EM_FAST]);
    for (int i = 0; i < c->count; ++i) {
        const struct em_point *p = c->point + i;
        printf("%s[%lu,%u,%u,%" PRIu64 ",%u]", i ? "," : "", p->khz, p->perf, p->uw, p->cost, p->skip);
    }
    fputs("]}", stdout);
}

unsigned long em_suggest(const struct em_curve *c, unsigned long base, enum smart_state state)
{
    if (c->status != EM_READY || (state != SMART_LIGHT_IDLE && state != SMART_MODERATE)) return base;
    bool light = state == SMART_LIGHT_IDLE;
    enum em_tier tier = light ? EM_ECO : EM_BALANCED;
    if (base <= c->reference[tier]) return base;
    for (int i = 1; i < c->count; ++i) {
        const struct em_point *hi = c->point + i, *lo = hi - 1, *top = c->point + c->count - 1;
        if (hi->khz != base) continue;
        if (hi->skip || lo->skip || lo->perf * 100u < hi->perf * (light ? 92u : 95u) ||
            (uint64_t)lo->cost * 100 > (uint64_t)hi->cost * (light ? 97 : 96) ||
            utility(lo, top, tier) <= utility(hi, top, tier)) return base;
        return lo->khz;
    }
    return base;
}

enum em_action em_gate(struct em_window *w, const struct smart_sample *s,
                       enum smart_state state, const char *fg, unsigned int generation)
{
    if (!fg || !*fg || strlen(fg) >= sizeof w->package || !s->screen_on || !s->discharging ||
        s->game || s->exempt || s->skip_learning || s->ms <= 0 ||
        s->interval_sec < 1 || s->interval_sec > 5 ||
        s->cpu_pct < 0 || s->cpu_peak_pct < 0 || s->gpu_pct < 0 ||
        (s->skin_mc < 5000 && s->soc_mc < 5000)) {
        *w = (struct em_window){0};
        return EM_BYPASS;
    }
    bool same = w->last_ms > 0 && generation == w->generation && !strcmp(w->package, fg) &&
                s->ms > w->last_ms && s->ms - w->last_ms <= 2000 * s->interval_sec + 500;
    if (!same) {
        *w = (struct em_window){.generation = generation};
        strcpy(w->package, fg);
    }
    w->last_ms = s->ms;
    /* Hold only an already selected ceiling in the same hot episode. Never
     * recompute a lower ceiling from a previous EM result. */
    if (state == SMART_SUSTAINED) {
        w->streak = 0;
        return same ? EM_HOLD : EM_BYPASS;
    }
    if ((state != SMART_LIGHT_IDLE && state != SMART_MODERATE) ||
        s->cpu_pct > 35 || s->cpu_weighted_pct > 35 || s->cpu_peak_pct > 60 || s->gpu_pct > 40 ||
        s->skin_mc >= 40000 || s->soc_mc >= 75000) {
        w->streak = 0;
        return EM_BYPASS;
    }
    if (w->streak < 3) ++w->streak;
    return w->streak == 3 ? EM_COMPARE : EM_BYPASS;
}
