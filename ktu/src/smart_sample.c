/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "smart_sample.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef KTU_SMART_SYSFS_ROOT
#define KTU_SMART_SYSFS_ROOT "/sys"
#endif
#ifndef KTU_SMART_PROC_STAT
#define KTU_SMART_PROC_STAT "/proc/stat"
#ifndef KTU_SMART_PROC_PSI
#define KTU_SMART_PROC_PSI "/proc/pressure/cpu"
#endif
#elif !defined(KTU_SMART_PROC_PSI)
/* A stat fixture must never silently sample pressure from the host. */
#define KTU_SMART_PROC_PSI KTU_SMART_PROC_STAT ".psi"
#endif
#ifndef KTU_CPU_ROOT
#define KTU_CPU_ROOT KTU_SMART_SYSFS_ROOT "/devices/system/cpu"
#endif
#define KGSL KTU_SMART_SYSFS_ROOT "/class/kgsl/kgsl-3d0/"
#define DEVFREQ KTU_SMART_SYSFS_ROOT "/class/devfreq/"
#define THERMAL KTU_SMART_SYSFS_ROOT "/class/thermal/"
#define BATTERY KTU_SMART_SYSFS_ROOT "/class/power_supply/battery/"

static int read_text(const char *path, char *text, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t r;
    do { r = read(fd, text, n - 1); } while (r < 0 && errno == EINTR);
    close(fd);
    if (r <= 0 || (size_t)r == n - 1 || memchr(text, '\0', (size_t)r)) return 0;
    while (r > 0 && strchr(" \r\n\t", text[r - 1])) --r;
    text[r] = '\0';
    return r > 0;
}

static int read_number(const char *path, int low, int high, int percent)
{
    char text[64], *end;
    if (!read_text(path, text, sizeof text)) return -1;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || end == text || value < low || value > high) return -1;
    end += strspn(end, " \t");
    if (percent && *end == '%') ++end;
    return *end ? -1 : (int)value;
}

static void reset_cpus(struct smart_sampler *s)
{
    s->cpu.valid = 0;
    for (size_t i = 0; i < SMART_MAX_CPUS; ++i) s->cores[i].valid = 0;
    s->last_cpu_ms = 0;
    s->previous_online = 0;
}

/* Linux PSI: some avg10=N.NN. Never borrow full, avg60 or a partial token.
 * Keep the kernel's hundredths until rounding to the Kin percent scale. */
static int cpu_pressure(void)
{
    char text[256];
    if (!read_text(KTU_SMART_PROC_PSI, text, sizeof text) || strncmp(text, "some ", 5)) return -1;
    text[strcspn(text, "\r\n")] = '\0';
    int result = -1;
    char *save = NULL;
    for (char *part = strtok_r(text + 5, " \t", &save); part; part = strtok_r(NULL, " \t", &save)) {
        if (strncmp(part, "avg10=", 6)) continue;
        const char *v = part + 6;
        size_t len = strspn(v, "0123456789");
        if (result >= 0 || !len || len > 3) return -1;
        int value = 0, fraction = 0;
        while (*v >= '0' && *v <= '9') value = value * 10 + (*v++ - '0');
        if (*v == '.') {
            ++v;
            len = strspn(v, "0123456789");
            if (!len || len > 2) return -1;
            fraction = (v[0] - '0') * 10 + (len == 2 ? v[1] - '0' : 0);
            v += len;
        }
        if (*v || value > 100 || (value == 100 && fraction)) return -1;
        result = value + (fraction >= 50);
    }
    return result;
}

static int cpu_delta(struct smart_cpu_counter *c, const char *text)
{
    uint64_t total = 0, idle = 0;
    int valid = c->valid;
    for (size_t i = 0; i < 8; ++i) {
        text += strspn(text, " \t");
        if (*text < '0' || *text > '9') { c->valid = 0; return -1; }
        char *end;
        errno = 0;
        uint64_t counter = (uint64_t)strtoull(text, &end, 10);
        if (errno || (*end && *end != ' ' && *end != '\t' && *end != '\n')) {
            c->valid = 0; return -1;
        }
        if (counter < c->fields[i] || counter - c->fields[i] > 1000000000ULL) valid = 0;
        else {
            uint64_t d = counter - c->fields[i];
            total += d;
            if (i == 3 || i == 4) idle += d;
        }
        c->fields[i] = counter;
        text = end;
    }
    c->valid = 1;
    return valid && total ? (int)((total - idle) * 100 / total) : -1;
}

static int cpu_usage(struct smart_sampler *s, int *peak, int *weighted)
{
    *peak = *weighted = -1;
    int sum = 0, weights = 0, complete = 1;
    FILE *fp = fopen(KTU_SMART_PROC_STAT, "re");
    if (!fp) { reset_cpus(s); return -1; }
    char text[512];
    if (!fgets(text, sizeof text, fp) || strncmp(text, "cpu ", 4) || !strchr(text, '\n')) {
        fclose(fp); reset_cpus(s); return -1;
    }
    int avg = cpu_delta(&s->cpu, text + 4);
    uint64_t seen = 0;
    while (fgets(text, sizeof text, fp) && !strncmp(text, "cpu", 3)) {
        if (!strchr(text, '\n') || text[3] < '0' || text[3] > '9') { complete = 0; break; }
        char *end;
        unsigned long id = strtoul(text + 3, &end, 10);
        if (id >= SMART_MAX_CPUS || (*end != ' ' && *end != '\t')) { complete = 0; continue; }
        uint64_t bit = UINT64_C(1) << id;
        if (seen & bit) { complete = 0; continue; }
        seen |= bit;
        int used = cpu_delta(&s->cores[id], end);
        if (used > *peak) *peak = used;
        if (used < 0) { complete = 0; continue; }
        if (!s->capacity[id]) {
            char path[SMART_PATH];
            int n = snprintf(path, sizeof path, KTU_CPU_ROOT "/cpu%lu/cpu_capacity", id);
            s->capacity[id] = n > 0 && (size_t)n < sizeof path ? read_number(path, 1, 8192, 0) : -1;
        }
        int cap = s->capacity[id];
        if (cap < 1) { complete = 0; continue; }
        /* Never multiply by current frequency: the controller caps it itself. */
        weights += cap;
        sum += used * cap;
    }
    if (ferror(fp)) { *peak = -1; reset_cpus(s); avg = -1; }
    if (avg >= 0 && complete && weights && seen == s->previous_online) *weighted = sum / weights;
    s->previous_online = seen;
    fclose(fp);
    for (size_t i = 0; i < SMART_MAX_CPUS; ++i)
        if (!(seen & (UINT64_C(1) << i))) s->cores[i].valid = 0;
    return avg;
}

static int gpu_usage(struct smart_sampler *s)
{
    int pct = read_number(KGSL "gpu_busy_percentage", 0, 100, 1);
    if (pct >= 0) return pct;
    char text[96], extra;
    unsigned long long busy, total;
    if (read_text(KGSL "gpubusy", text, sizeof text) &&
        sscanf(text, "%llu %llu %c", &busy, &total, &extra) == 2 &&
        total > 0 && total <= 10000000000ULL && busy <= total) return (int)(busy * 100 / total);
    return s->gpu_load[0] ? read_number(s->gpu_load, 0, 100, 1) : -1;
}

static int temp_kind(const char *type)
{
    if (strcasestr(type, "trip") || strcasestr(type, "limit") || strcasestr(type, "cooling")) return 0;
    if (!strncasecmp(type, "skin", 4) || !strncasecmp(type, "shell", 5) ||
        !strncasecmp(type, "back-therm", 10)) return 2;
    if (!strncasecmp(type, "cpu", 3) || !strncasecmp(type, "ap-therm", 8) ||
        !strncasecmp(type, "prime", 5) || !strncasecmp(type, "gold", 4) ||
        !strncasecmp(type, "silver", 6) || !strncasecmp(type, "apc", 3) ||
        !strcasecmp(type, "soc") || !strcasecmp(type, "soc-thermal")) return 1;
    return 0;
}

static int priority_of(const char *type, int kind)
{
    if (kind == 1) {
        if (strcasestr(type, "prime") || strcasestr(type, "cpu-big")) return 3;
        return strcasestr(type, "gold") ? 2 : 1;
    }
    if (strcasestr(type, "virt") || strcasestr(type, "skin-msm")) return 1;
    return !strncasecmp(type, "shell", 5) ? 3 : 2;
}

/* A disabled shell sensor may still return its last (cold) value. The mode
 * of a CPU zone controls kernel mitigation, not validity of its live temp. */
static int temperature(const struct smart_sensor *p)
{
    if (p->kind == 2) {
        char path[SMART_PATH], mode[32];
        size_t n = strnlen(p->path, sizeof path);
        if (n < 5 || n == sizeof path || strcmp(p->path + n - 5, "/temp")) return -1;
        memcpy(path, p->path, n - 4);
        memcpy(path + n - 4, "mode", 5);
        if (read_text(path, mode, sizeof mode) && !strcasecmp(mode, "disabled")) return -1;
    }
    int v = read_number(p->path, 1, 140000, 0);
    if (v <= 0) return -1;
    if (v <= 140) v *= 1000;
    else if (v >= 200 && v <= 1400) v *= 100;
    if (v < 5000 || (p->kind == 2 && v >= 70000)) return -1;
    return v;
}

static void discover(struct smart_sampler *s, int64_t ms)
{
    s->sensor_count = 0;
    /* Retry missing weights at the normal discovery cadence, not every tick. */
    for (size_t i = 0; i < SMART_MAX_CPUS; ++i)
        if (s->capacity[i] < 0) s->capacity[i] = 0;
    s->gpu_load[0] = '\0';
    s->next_scan = ms + 60000;
    DIR *d = opendir(THERMAL);
    if (d) {
        struct dirent *e;
        unsigned int counts[3] = {0};
        while ((e = readdir(d)) != NULL) {
            if (strncmp(e->d_name, "thermal_zone", 12) || !e->d_name[12] ||
                strspn(e->d_name + 12, "0123456789") != strlen(e->d_name + 12)) continue;
            char path[SMART_PATH], type[96];
            int n = snprintf(path, sizeof path, THERMAL "%s/type", e->d_name);
            if (n < 0 || (size_t)n >= sizeof path || !read_text(path, type, sizeof type)) continue;
            int kind = temp_kind(type);
            if (!kind) continue;
            int priority = priority_of(type, kind);
            unsigned int slot = s->sensor_count;
            if (counts[kind] >= (kind == 1 ? 16U : 8U)) {
                int lowest = priority;
                for (unsigned int i = 0; i < s->sensor_count; ++i) {
                    if (s->sensors[i].kind == kind && s->sensors[i].priority < lowest) {
                        slot = i; lowest = s->sensors[i].priority;
                    }
                }
                if (slot == s->sensor_count) continue;
            }
            if (slot >= SMART_MAX_THERMAL) continue;
            struct smart_sensor next = {.kind = kind, .priority = priority};
            n = snprintf(next.path, sizeof next.path, THERMAL "%s/temp", e->d_name);
            if (n < 0 || (size_t)n >= sizeof next.path) continue;
            s->sensors[slot] = next;
            if (slot == s->sensor_count) { ++s->sensor_count; ++counts[kind]; }
        }
        closedir(d);
    }
    d = opendir(DEVFREQ);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcasestr(e->d_name, "mali") && !strcasestr(e->d_name, "gpu")) continue;
            int n = snprintf(s->gpu_load, sizeof s->gpu_load, DEVFREQ "%s/load", e->d_name);
            if (n > 0 && (size_t)n < sizeof s->gpu_load && read_number(s->gpu_load, 0, 100, 1) >= 0) break;
            s->gpu_load[0] = '\0';
        }
        closedir(d);
    }
}

struct smart_sample smart_sample_read(struct smart_sampler *s, int64_t ms, int interval_sec,
                                      int screen_on, int game, int exempt)
{
    struct smart_sample m = {.ms = ms, .interval_sec = interval_sec, .bucket = -1,
        .cpu_pct = -1, .cpu_peak_pct = -1, .cpu_weighted_pct = -1, .cpu_psi_pct = -1,
        .gpu_pct = -1, .soc_mc = -1, .skin_mc = -1, .battery_pct = -1,
        .screen_on = screen_on, .game = game, .exempt = exempt};
    time_t epoch = time(NULL);
    struct tm tm;
    if (epoch > 1577836800L && localtime_r(&epoch, &tm)) {
        m.epoch = epoch; m.bucket = smart_bucket_id(tm.tm_hour, tm.tm_wday);
    }
    char status[48];
    if (read_text(BATTERY "status", status, sizeof status)) {
        m.discharging = !strcasecmp(status, "Discharging");
        m.charging = !strcasecmp(status, "Charging") || !strcasecmp(status, "Full");
    }
    if (game || exempt || !screen_on) { reset_cpus(s); return m; }
    if (!s->next_scan || ms >= s->next_scan) discover(s, ms);
    int64_t gap_limit = (interval_sec > 0 ? (int64_t)interval_sec : 1) * 2000 + 5000;
    if (s->last_cpu_ms > 0 && (ms <= s->last_cpu_ms || ms - s->last_cpu_ms > gap_limit)) reset_cpus(s);
    m.cpu_pct = cpu_usage(s, &m.cpu_peak_pct, &m.cpu_weighted_pct);
    m.cpu_psi_pct = cpu_pressure();
    s->last_cpu_ms = ms;
    m.gpu_pct = gpu_usage(s);
    m.battery_pct = read_number(BATTERY "capacity", 0, 100, 0);
    int virtual_skin = -1;
    for (unsigned int i = 0; i < s->sensor_count; ++i) {
        struct smart_sensor *p = s->sensors + i;
        int v = temperature(p);
        /* Keep the hottest real shell and the hottest CPU. A modeled skin
         * is a fallback only, never substitute a trip threshold for a sample. */
        int *to = p->kind == 1 ? &m.soc_mc : p->priority == 1 ? &virtual_skin : &m.skin_mc;
        if (v > *to) *to = v;
    }
    if (m.skin_mc < 0) m.skin_mc = virtual_skin;
    return m;
}
