/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Optional whole-device A/B observation. No actuators, no persisted training. */
#define _GNU_SOURCE
#include "power_observe.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef KTU_CPU_ROOT
#define KTU_CPU_ROOT "/sys/devices/system/cpu"
#endif
#ifndef KTU_SMART_SYSFS_ROOT
#define KTU_SMART_SYSFS_ROOT "/sys"
#endif
#ifndef KTU_BACKLIGHT_ROOT
#define KTU_BACKLIGHT_ROOT "/sys/class/backlight"
#endif
#define BAT KTU_SMART_SYSFS_ROOT "/class/power_supply/battery/"

void po_clear(struct po_ctx *c, const char *reason)
{
    /* Never inspect the previous contents: a full reset also initializes c. */
    bool reset = !reason || !strcmp(reason, "off") || !strcmp(reason, "model") ||
                 !strcmp(reason, "reset");
    memset(c, 0, reset ? sizeof *c : offsetof(struct po_ctx, recent));
    c->report.state = reason;
    c->report.policy = -1;
}

static bool read_node(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode);
    size_t n = 0;
    while (ok && n < cap) {
        ssize_t got = read(fd, buf+n, cap-n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) { ok = got == 0; break; }
        n += (size_t)got;
    }
    close(fd);
    if (!ok || n < 2 || n == cap || buf[n-1] != '\n' || memchr(buf, 0, n)) return false;
    buf[n-1] = 0;
    return true;
}

static int scalar(const char *path, int lo, int hi)
{
    char buf[32], *end;
    if (!read_node(path, buf, sizeof buf) || *buf < '0' || *buf > '9') return -1;
    errno = 0;
    long x = strtol(buf, &end, 10);
    return errno || *end || x < lo || x > hi ? -1 : (int)x;
}

static int panel(char *name, size_t cap)
{
    DIR *d = opendir(KTU_BACKLIGHT_ROOT);
    if (!d) return -1;
    int value = -1;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) { if (errno) value = -1; break; }
        if (e->d_name[0] == '.') continue;
        char path[512];
        int n = snprintf(path, sizeof path, KTU_BACKLIGHT_ROOT "/%s/brightness", e->d_name);
        if (n <= 0 || (size_t)n >= sizeof path) { value = -1; break; }
        int brightness = scalar(path, 0, 1000000);
        if (brightness < 0) { value = -1; break; }
        if (!brightness) continue;
        /* A blanked panel may retain its brightness. bl_power is optional. */
        n = snprintf(path, sizeof path, KTU_BACKLIGHT_ROOT "/%s/bl_power", e->d_name);
        if (n <= 0 || (size_t)n >= sizeof path) { value = -1; break; }
        errno = 0;
        int power = scalar(path, 0, 4);
        if (power < 0 && errno != ENOENT) { value = -1; break; }
        if (power > 0) continue;
        if (value >= 0 || strlen(e->d_name) >= cap) { value = -1; break; }
        strcpy(name, e->d_name);
        value = brightness;
    }
    closedir(d);
    return value;
}

static bool snapshot(int id, struct po_stat *a)
{
    char buf[4097], path[512];
    int len = snprintf(path, sizeof path, KTU_CPU_ROOT "/cpufreq/policy%d/stats/time_in_state", id);
    if (id < 0 || id > 31 || len <= 0 || (size_t)len >= sizeof path || !read_node(path, buf, sizeof buf)) return false;
    char *s = buf;
    a->n = 0;
    for (;;) {
        char *end;
        if (a->n >= PO_STATES || *s < '0' || *s > '9') return false;
        errno = 0;
        unsigned long f = strtoul(s, &end, 10);
        if (errno || f < 10000 || f > 10000000 || (*end != ' ' && *end != '\t')) return false;
        s = end + strspn(end, " \t");
        if (*s < '0' || *s > '9') return false;
        unsigned long long t = strtoull(s, &end, 10);
        if (errno || (*end && *end != '\n')) return false;
        for (int i = 0; i < a->n; ++i) if (a->freq[i] == f) return false;
        a->freq[a->n] = (uint32_t)f;
        a->time[a->n++] = t;
        if (!*end) break;
        s = end+1;
    }
    return a->n >= 2;
}

static int rank_of(const struct po_domain *p, uint32_t f)
{
    for (int i = 0; i < p->count; ++i) if (p->table[i] == f) return i;
    return -1;
}

static int dominant(const struct po_stat *a, const struct po_stat *b,
                    const struct po_domain *p, uint64_t expected)
{
    if (a->n != b->n || !expected) return 0;
    int matched = 0, result = 0;
    uint64_t sum = 0, longest = 0;
    for (int i = 0; i < b->n; ++i) {
        if (a->freq[i] != b->freq[i] || b->time[i] < a->time[i]) return 0;
        uint64_t dt = b->time[i] - a->time[i];
        if (dt > 2 * expected) return 0;
        if (rank_of(p, b->freq[i]) < 0) {
            if (dt) return 0; /* Never count time at a boost or unknown OPP. */
            continue;
        }
        ++matched;
        sum += dt;
        if (dt > longest) { longest = dt; result = (int)b->freq[i]; }
    }
    if (matched != p->count || sum*100 < expected*95 || sum*100 > expected*105 || longest*10 < sum*9) return 0;
    return result;
}

/* A/B/B/A: the only differing dominant frequency must be one adjacent
 * step on a domain with no validated EM. Preserve the direction of the
 * readings, including ties and apparent regressions. Never emit savings. */
static void compare(struct po_ctx *c, const struct po_domain *p)
{
    struct po_report *r = &c->report;
    const struct po_row *a = c->rows;
    r->state = "unmatched";
    int d = -1;
    for (int i = 0; i < c->count; ++i) {
        if (a[0].khz[i] != a[3].khz[i] || a[1].khz[i] != a[2].khz[i]) return;
        if (a[0].khz[i] == a[1].khz[i]) continue;
        if (d != -1 || !p[i].missing) return;
        d = i;
    }
    if (d < 0) return;
    int x = rank_of(p+d, a[0].khz[d]), y = rank_of(p+d, a[1].khz[d]);
    if (x < 0 || y < 0 || abs(x-y) != 1) return;
    for (int m = 0; m < 4; ++m) for (int j = m+1; j < 4; ++j) {
        if (abs(a[m].cpu-a[j].cpu) > 2 || abs(a[m].peak-a[j].peak) > 5 ||
            abs(a[m].gpu-a[j].gpu) > 3 || abs(a[m].temp-a[j].temp) > 1500 ||
            abs(a[m].uv-a[j].uv) > 50000) return;
    }
    if (abs(a[0].uw-a[3].uw) > a[0].uw/10 || abs(a[1].uw-a[2].uw) > a[1].uw/10) return;
    r->state = "paired";
    r->policy = p[d].id;
    r->low_khz = a[x < y ? 0 : 1].khz[d];
    r->high_khz = a[x < y ? 1 : 0].khz[d];
    int u = (a[0].uw + a[3].uw)/2, v = (a[1].uw + a[2].uw)/2;
    r->low_uw = x < y ? u : v;
    r->high_uw = x < y ? v : u;
}

static void complete(struct po_ctx *c, const struct po_domain *p, int64_t dt)
{
    int drop = c->start_charge - c->prev_charge;
    if (dt > 71000 || c->samples < 12 || c->changes < 6 || drop < 500 ||
        drop > 180000 || c->largest > drop/4) {
        po_clear(c, "meter"); return;
    }
    long hz = sysconf(_SC_CLK_TCK);
    if (hz < 10 || hz > 10000) { po_clear(c, "residency"); return; }
    struct po_stat end = {0};
    struct po_row row = {0};
    for (int i = 0; i < c->count; ++i) {
        if (!snapshot(p[i].id, &end) ||
            !(row.khz[i] = dominant(c->start+i, &end, p+i, (uint64_t)dt * hz / 1000))) {
            po_clear(c, "residency"); return;
        }
        c->start[i] = end;
    }
    row.cpu = c->cpu_sum / c->samples;
    row.peak = c->peak_sum / c->samples;
    row.gpu = c->gpu_sum / c->samples;
    row.temp = c->temp_sum / c->samples;
    row.uv = c->uv_sum / c->samples;
    /* uAh * uV * 3.6 / ms -> uW, battery-side average only. */
    int64_t uw = (int64_t)drop * row.uv * 36 / (10 * dt);
    if (uw < 100000 || uw > 20000000) { po_clear(c, "meter"); return; }
    row.uw = (int)uw;
    c->rows[c->report.windows++] = row;
    c->report.latest_uw = row.uw;
    c->report.state = "collecting";
    if (c->report.windows == 4) compare(c, p);
    /* Snapshot only after all checks and any A/B/B/A comparison. */
    c->recent = c->report;
    c->recent_ms = c->previous_ms;
    c->start_charge = c->prev_charge;
    c->window_ms = c->previous_ms;
    c->samples = c->changes = c->largest = 0;
    c->cpu_sum = c->peak_sum = c->gpu_sum = c->temp_sum = c->uv_sum = 0;
}

static bool valid_tables(const struct po_domain *p, int n, unsigned *missing)
{
    if (!p || n <= 0 || n > PO_MAX) return false;
    *missing = 0;
    for (int i = 0; i < n; ++i) {
        if (p[i].id < 0 || p[i].id > 31 || p[i].count < 2 ||
            p[i].count > 64 || !p[i].table) return false;
        for (int j = 0; j < i; ++j) if (p[j].id == p[i].id) return false;
        for (int j = 0; j < p[i].count; ++j) {
            unsigned long f = p[i].table[j];
            if (f < 10000 || f > 10000000 || (j && p[i].table[j-1] >= f)) return false;
        }
        if (p[i].missing) *missing |= 1u << i;
    }
    return true;
}

void po_tick(struct po_ctx *c, const struct smart_sample *s, const char *fg,
             unsigned generation, const struct po_domain *p, int n)
{
    unsigned mask;
    if (!valid_tables(p, n, &mask)) { po_clear(c, "table"); return; }
    if (!mask || !s || !fg || !*fg || strlen(fg) >= sizeof c->fg || !s->screen_on ||
        !s->discharging || s->game || s->exempt || s->skip_learning || s->ms <= 0 ||
        s->interval_sec < 1 || s->interval_sec > 5 || s->cpu_pct < 0 || s->cpu_pct > 35 ||
        s->cpu_peak_pct < 0 || s->cpu_peak_pct > 60 || s->gpu_pct < 0 || s->gpu_pct > 40 ||
        s->battery_pct < 10 || s->battery_pct > 100 || s->soc_mc >= 75000 || s->skin_mc >= 40000) {
        po_clear(c, "guard"); return;
    }
    int skin = s->skin_mc >= 5000, t = skin ? s->skin_mc : s->soc_mc;
    if (t < 5000) { po_clear(c, "guard"); return; }
    if (c->first_ms) {
        bool same = !strcmp(c->fg,fg) && c->generation == generation && c->count == n &&
                    c->missing == mask && s->ms > c->previous_ms &&
                    s->ms-c->previous_ms >= 500 && s->ms-c->previous_ms <= s->interval_sec*2000+500 &&
                    s->ms-c->first_ms <= 300000;
        for (int i = 0; same && i < n; ++i) same = c->ids[i] == p[i].id;
        if (!same) { po_clear(c, "boundary"); return; }
    }
    char panel_name[sizeof c->panel_name];
    int light = panel(panel_name, sizeof panel_name);
    if (light < 1) { po_clear(c, "panel"); return; }
    int charge = scalar(BAT "charge_counter", 1, 30000000);
    int voltage = scalar(BAT "voltage_now", 2800000, 5200000);
    int full = scalar(BAT "charge_full", 500000, 30000000);
    if (full < 0 || charge < 0 || charge > full || voltage < 0 ||
        abs((int)((int64_t)charge * 100 / full) - s->battery_pct) > 12) {
        po_clear(c, "meter"); return;
    }
    if (!c->first_ms) {
        po_clear(c, "warming");
        c->first_ms = c->window_ms = c->previous_ms = s->ms;
        c->count = n;
        c->generation = generation;
        c->missing = mask;
        c->skin = skin;
        c->temp = t;
        c->light = light;
        strcpy(c->panel_name, panel_name);
        c->uv = voltage;
        c->full = full;
        c->start_charge = c->prev_charge = charge;
        strcpy(c->fg, fg);
        for (int i = 0; i < n; ++i) {
            c->ids[i] = p[i].id;
            if (!snapshot(p[i].id, c->start+i)) { po_clear(c, "residency"); return; }
        }
        return;
    }
    if (c->light != light || strcmp(c->panel_name, panel_name) ||
        c->skin != skin || abs(c->temp - t) > 2000 ||
        abs(c->uv - voltage) > 100000 || c->full != full || charge > c->prev_charge) {
        po_clear(c, "drift"); return;
    }
    /* Keep the last pair visible for one minute, then start a fresh cohort. */
    if (c->report.windows == 4) {
        if (s->ms - c->window_ms >= 60000) po_clear(c, "expired");
        else { c->previous_ms = s->ms; c->prev_charge = charge; }
        return;
    }
    c->previous_ms = s->ms;
    int delta = c->prev_charge - charge;
    if (delta > 0) ++c->changes;
    if (delta > c->largest) c->largest = delta;
    c->prev_charge = charge;
    ++c->samples;
    c->cpu_sum += s->cpu_pct;
    c->peak_sum += s->cpu_peak_pct;
    c->gpu_sum += s->gpu_pct;
    c->temp_sum += t;
    c->uv_sum += voltage;
    int64_t dt = s->ms - c->window_ms;
    /* With jitter 11 intervals can reach 60 s. Allow a 12th through 71 s. */
    if ((dt >= 60000 && c->samples >= 12) || dt >= 71000) complete(c, p, dt);
}
