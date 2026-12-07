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
    if (r <= 0) return 0;
    while (r > 0 && strchr(" \r\n\t", text[r - 1]) && text[r - 1] != '\0') --r;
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

static int cpu_usage(struct smart_sampler *s, int *peak)
{
    *peak = -1;
    FILE *fp = fopen(KTU_SMART_PROC_STAT, "re");
    if (!fp) { reset_cpus(s); return -1; }
    char text[512];
    if (!fgets(text, sizeof text, fp) || strncmp(text, "cpu ", 4) || !strchr(text, '\n')) {
        fclose(fp); reset_cpus(s); return -1;
    }
    int avg = cpu_delta(&s->cpu, text + 4);
    uint64_t seen = 0;
    while (fgets(text, sizeof text, fp) && !strncmp(text, "cpu", 3)) {
        if (!strchr(text, '\n') || text[3] < '0' || text[3] > '9') break;
        char *end;
        unsigned long id = strtoul(text + 3, &end, 10);
        if (id >= SMART_MAX_CPUS || (*end != ' ' && *end != '\t')) continue;
        uint64_t bit = UINT64_C(1) << id;
        if (seen & bit) continue;
        seen |= bit;
        int used = cpu_delta(&s->cores[id], end);
        if (used > *peak) *peak = used;
    }
    if (ferror(fp)) { *peak = -1; reset_cpus(s); avg = -1; }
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
    if (!strncasecmp(type, "skin", 4) || !strncasecmp(type, "shell", 5)) return 2;
    if (!strncasecmp(type, "cpu", 3) || !strncasecmp(type, "ap-therm", 8) ||
        !strcasecmp(type, "soc") || !strcasecmp(type, "soc-thermal")) return 1;
    return 0;
}

static void discover(struct smart_sampler *s, int64_t ms)
{
    s->sensor_count = 0;
    s->gpu_load[0] = '\0';
    s->next_scan = ms + 60000;
    DIR *d = opendir(THERMAL);
    if (d) {
        struct dirent *e;
        unsigned int counts[3] = {0};
        while ((e = readdir(d)) != NULL && s->sensor_count < SMART_MAX_THERMAL) {
            if (strncmp(e->d_name, "thermal_zone", 12) || !e->d_name[12] ||
                strspn(e->d_name + 12, "0123456789") != strlen(e->d_name + 12)) continue;
            char path[SMART_PATH], type[96];
            int n = snprintf(path, sizeof path, THERMAL "%s/type", e->d_name);
            if (n < 0 || (size_t)n >= sizeof path || !read_text(path, type, sizeof type)) continue;
            int kind = temp_kind(type);
            if (!kind || counts[kind] >= (kind == 1 ? 16U : 8U)) continue;
            struct smart_sensor *sensor = s->sensors + s->sensor_count;
            n = snprintf(sensor->path, sizeof sensor->path, THERMAL "%s/temp", e->d_name);
            if (n < 0 || (size_t)n >= sizeof sensor->path) continue;
            sensor->kind = kind;
            ++s->sensor_count;
            ++counts[kind];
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
        .cpu_pct = -1, .cpu_peak_pct = -1, .gpu_pct = -1, .soc_mc = -1, .skin_mc = -1, .battery_pct = -1,
        .screen_on = screen_on, .game = game, .exempt = exempt};
    time_t epoch = time(NULL);
    struct tm tm;
    if (epoch > 1577836800L && localtime_r(&epoch, &tm)) {
        m.epoch = epoch; m.bucket = smart_bucket_id(tm.tm_hour, tm.tm_wday);
    }
    char status[48];
    m.discharging = read_text(BATTERY "status", status, sizeof status) && !strcmp(status, "Discharging");
    if (game || exempt || !screen_on) { reset_cpus(s); return m; }
    if (!s->next_scan || ms >= s->next_scan) discover(s, ms);
    int64_t gap_limit = (interval_sec > 0 ? (int64_t)interval_sec : 1) * 2000 + 5000;
    if (s->last_cpu_ms > 0 && (ms <= s->last_cpu_ms || ms - s->last_cpu_ms > gap_limit)) reset_cpus(s);
    m.cpu_pct = cpu_usage(s, &m.cpu_peak_pct);
    s->last_cpu_ms = ms;
    m.gpu_pct = gpu_usage(s);
    m.battery_pct = read_number(BATTERY "capacity", 0, 100, 0);
    for (unsigned int i = 0; i < s->sensor_count; ++i) {
        struct smart_sensor *p = s->sensors + i;
        int v = read_number(p->path, 1000, 140000, 0);
        int *to = p->kind == 1 ? &m.soc_mc : &m.skin_mc;
        if (v > *to && (p->kind == 1 || v < 70000)) *to = v;
    }
    return m;
}
