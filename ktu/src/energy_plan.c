/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "energy_plan.h"
#include <errno.h>
#include <fcntl.h>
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

static bool matching_domain(int pd, int policy, int id)
{
    char buf[256];
    /* MICROWATTS, optionally SKIP_INEFFICIENCIES; never ARTIFICIAL. */
    if (!line_at(pd, "flags", buf, sizeof buf) ||
        (strcmp(buf, "0x1") && strcmp(buf, "0x3"))) return false;
    if (!line_at(pd, "cpus", buf, sizeof buf)) return false;
    uint64_t mask = cpu_mask(buf, true);
    return (mask & (UINT64_C(1) << id)) && line_at(policy, "related_cpus", buf, sizeof buf) &&
           mask == cpu_mask(buf, false);
}

/* Cross-check the complete, unique, regular OPP set against the original
 * sysfs node. Never fill a missing point from boost or cpuinfo_max_freq. */
static bool matching_table(int policy, const unsigned long *f, int n, unsigned long top)
{
    char buf[2048];
    if (n < EM_TIERS || n > EM_MAX_POINTS || f[n - 1] != top ||
        !line_at(policy, "scaling_available_frequencies", buf, sizeof buf)) return false;
    for (int i = 0; i < n; ++i)
        if (f[i] < 10000 || f[i] > 10000000 || (i && f[i - 1] >= f[i])) return false;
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

static bool get_point(int pd, unsigned long f, struct em_point *out)
{
    char dir[48];
    snprintf(dir, sizeof dir, "ps:%lu", f);
    int ps = openat(pd, dir, DIR_FLAGS);
    if (ps < 0) return false;
    uint32_t khz;
    bool ok = unsigned_at(ps, "frequency", 10000000, &khz) && khz == f &&
        unsigned_at(ps, "performance", 1024, &out->perf) && out->perf &&
        unsigned_at(ps, "power", 64000000, &out->uw) && out->uw &&
        unsigned_at(ps, "cost", 64000000, &out->cost) && out->cost &&
        unsigned_at(ps, "inefficient", 1, &out->skip) &&
        out->cost == out->uw * 10u / out->perf;
    close(ps);
    out->khz = f;
    return ok;
}

/* Same-cluster utility: maximize w*capacity/capacity_max - power/power_max.
 * Signed products <= 250*1024*64000000. No floats, no cross-cluster scores. */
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
        if (i && (p->perf <= c->point[i-1].perf || p->uw <= c->point[i-1].uw)) return false;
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

void em_load(struct em_curve *c, int root, const char *cpu_root, int id,
             const unsigned long *frequencies, int n, unsigned long maximum)
{
    *c = (struct em_curve){0};
    if (root < 0 || id < 0 || id >= 64) return;
    char path[PATH_MAX];
    int len = snprintf(path, sizeof path, "%s/cpufreq/policy%d", cpu_root, id);
    if (len <= 0 || (size_t)len >= sizeof path) return;
    int policy = open(path, DIR_FLAGS);
    if (policy < 0) return;
    snprintf(path, sizeof path, "cpu%d", id);
    int pd = openat(root, path, DIR_FLAGS);
    enum em_result result = EM_MISSING;
    if (pd >= 0) {
        if (!matching_table(policy, frequencies, n, maximum)) result = EM_BAD_TABLE;
        else if (!matching_domain(pd, policy, id)) result = EM_BAD_DOMAIN;
        else {
            result = EM_BAD_POINT;
            int i = 0;
            for (; i < n && get_point(pd, frequencies[i], c->point + i); ++i) {}
            if (i == n && fit(c, n)) result = EM_READY;
        }
        close(pd);
    }
    close(policy);
    if (result != EM_READY) *c = (struct em_curve){0};
    c->status = result;
}

const char *em_mode_name(enum em_mode mode)
{
    return mode == EM_APPLY ? "apply" : mode == EM_OBSERVE ? "observe" : "off";
}

void em_print_policy(const struct em_curve *c, int id)
{
    static const char *const reason[] = {"missing", "frequency_table", "domain", "curve", "ready"};
    printf("{\"pol\":\"policy%d\",\"status\":\"%s\",\"regular\":%d,\"usable\":%d,\"reference_khz\":",
           id, reason[c->status], c->count, c->usable);
    if (c->status != EM_READY) { fputs("null,\"points\":[]}", stdout); return; }
    printf("{\"eco\":%lu,\"balanced\":%lu,\"performance\":%lu,\"fast\":%lu},\"points\":[",
           c->reference[EM_ECO], c->reference[EM_BALANCED], c->reference[EM_PERF], c->reference[EM_FAST]);
    for (int i = 0; i < c->count; ++i) {
        const struct em_point *p = c->point + i;
        printf("%s[%lu,%u,%u,%u,%u]", i ? "," : "", p->khz, p->perf, p->uw, p->cost, p->skip);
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
        s->cpu_pct > 35 || s->cpu_peak_pct > 60 || s->gpu_pct > 40 ||
        s->skin_mc >= 40000 || s->soc_mc >= 75000) {
        w->streak = 0;
        return EM_BYPASS;
    }
    if (w->streak < 3) ++w->streak;
    return w->streak == 3 ? EM_COMPARE : EM_BYPASS;
}
