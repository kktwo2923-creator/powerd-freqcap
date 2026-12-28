/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/smart_sample.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void cpus(int tick, int iowait, int reset)
{
    FILE *fp = fopen(KTU_SMART_PROC_STAT, "w");
    assert(fp);
    /* One saturated CPU on an eight-CPU device; /proc/stat includes iowait. */
    int total = (tick + 1) * 100;
    int work = iowait ? 200 : total;
    int wait = iowait ? 100 : 0;
    fprintf(fp, "cpu  %d 0 0 %d %d 0 0 0 0 0\n", work, total * 7, wait);
    fprintf(fp, "cpu0 %d 0 0 0 %d 0 0 0 0 0\n", reset ? 0 : work, wait);
    for (int i = 1; i < 8; ++i) fprintf(fp, "cpu%d 0 0 0 %d 0 0 0 0 0 0\n", i, total);
    fclose(fp);
}

static void put(const char *path, const char *value)
{
    FILE *fp = fopen(path, "w");
    assert(fp && fputs(value, fp) >= 0 && !fclose(fp));
}

/* KTU_SMART_PROC_STAT and KTU_SMART_SYSFS_ROOT are isolated by the test runner. */
#define CPU_ROOT KTU_SMART_SYSFS_ROOT "/devices/system/cpu"
#define PSI_FILE KTU_SMART_PROC_STAT ".psi"
static void weighted_pressure(void)
{
    struct smart_sampler s = {0};
    mkdir(KTU_SMART_SYSFS_ROOT, 0700);
    mkdir(KTU_SMART_SYSFS_ROOT "/devices", 0700);
    mkdir(KTU_SMART_SYSFS_ROOT "/devices/system", 0700);
    mkdir(CPU_ROOT, 0700);
    for (int i = 0; i < 8; ++i) {
        char path[512];
        snprintf(path, sizeof path, CPU_ROOT "/cpu%d", i);
        mkdir(path, 0700);
        snprintf(path, sizeof path, CPU_ROOT "/cpu%d/cpu_capacity", i);
        put(path, i ? "256\n" : "1024\n");
    }
    cpus(0, 0, 0);
    put(PSI_FILE, "some avg10=19.50 avg60=70.00 total=12\nfull avg10=99.00\n");
    struct smart_sample a = smart_sample_read(&s, 1000, 3, 1, 0, 0);
    assert(a.cpu_weighted_pct == -1 && a.cpu_psi_pct == 20);
    cpus(1, 0, 0);
    a = smart_sample_read(&s, 4000, 3, 1, 0, 0);
    assert(a.cpu_pct == 12 && a.cpu_weighted_pct == 36 && a.cpu_peak_pct == 100);
    cpus(2, 0, 1);
    a = smart_sample_read(&s, 7000, 3, 1, 0, 0);
    assert(a.cpu_weighted_pct == -1);
    const char *bad[] = {"full avg10=60.00", "some avg10=100.01", "some avg10=1X",
                         "some avg10=30 avg10=31", "some avg60=65\nfull avg10=95", "some avg10=-1"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        put(PSI_FILE, bad[i]);
        a = smart_sample_read(&s, 10000 + 3000 * (int)i, 3, 1, 0, 0);
        assert(a.cpu_psi_pct == -1);
    }
    FILE *fp = fopen(PSI_FILE, "w");
    assert(fp && fprintf(fp, "some avg10=90 %0300d", 0) > 255 && !fclose(fp));
    assert(smart_sample_read(&s, 27000, 3, 1, 0, 0).cpu_psi_pct == -1);
    fp = fopen(PSI_FILE, "w");
    assert(fp && fprintf(fp, "some avg10=90%cignored", 0) > 0 && !fclose(fp));
    assert(smart_sample_read(&s, 28000, 3, 1, 0, 0).cpu_psi_pct == -1);
    put(PSI_FILE, "some avg10=95.00");
    a = smart_sample_read(&s, 30000, 3, 1, 1, 0);
    assert(a.cpu_psi_pct == -1 && a.cpu_weighted_pct == -1);
    assert(!unlink(CPU_ROOT "/cpu7/cpu_capacity"));
    s = (struct smart_sampler){0};
    cpus(0, 0, 0); (void)smart_sample_read(&s, 31000, 3, 1, 0, 0);
    cpus(1, 0, 0); a = smart_sample_read(&s, 34000, 3, 1, 0, 0);
    assert(a.cpu_weighted_pct == -1 && a.cpu_pct == 12);
    assert(!unlink(PSI_FILE));
    puts("PASS: capacity weighting, missing core, reset, PSI boundaries and game handoff");
}

#define ZONE KTU_SMART_SYSFS_ROOT "/class/thermal/thermal_zone"
static void thermal_and_supply(void)
{
    mkdir(KTU_SMART_SYSFS_ROOT "/class", 0700);
    mkdir(KTU_SMART_SYSFS_ROOT "/class/thermal", 0700);
    mkdir(KTU_SMART_SYSFS_ROOT "/class/power_supply", 0700);
    mkdir(KTU_SMART_SYSFS_ROOT "/class/power_supply/battery", 0700);
    const char *status = KTU_SMART_SYSFS_ROOT "/class/power_supply/battery/status";
    const char *types[] = {"cpu-hw-trip-0", "prime-0", "shell_frame", "skin-virt"};
    const char *values[] = {"117000", "85", "369", "50000"};
    for (int i = 0; i < 4; ++i) {
        char path[512];
        snprintf(path, sizeof path, ZONE "%d", i); mkdir(path, 0700);
        snprintf(path, sizeof path, ZONE "%d/type", i); put(path, types[i]);
        snprintf(path, sizeof path, ZONE "%d/temp", i); put(path, values[i]);
    }
    put(ZONE "1/mode", "disabled"); put(ZONE "2/mode", "enabled");
    put(status, "Discharging");
    struct smart_sampler s = {0};
    struct smart_sample a = smart_sample_read(&s, 1000, 3, 1, 0, 0);
    assert(a.soc_mc == 85000 && a.skin_mc == 36900 && a.discharging && !a.charging);
    put(ZONE "2/mode", "disabled"); put(status, "Not charging");
    a = smart_sample_read(&s, 4000, 3, 1, 0, 0);
    assert(a.skin_mc == 50000 && !a.charging && !a.discharging);
    put(ZONE "3/mode", "disabled"); put(status, "Full");
    a = smart_sample_read(&s, 7000, 3, 1, 0, 0);
    assert(a.skin_mc == -1 && a.soc_mc == 85000 && a.charging && !a.discharging);
    assert(!unlink(ZONE "3/mode"));
    puts("PASS: trip exclusion, real shell, disabled mode, units and tri-state power");
}

int main(void)
{
    struct smart_sampler s = {0};
    cpus(0, 0, 0);
    struct smart_sample a = smart_sample_read(&s, 1000, 3, 1, 0, 0);
    assert(a.cpu_pct == -1);
    cpus(1, 0, 0);
    a = smart_sample_read(&s, 4000, 3, 1, 0, 0);
    printf("one busy core: average=%d%%\n", a.cpu_pct);
    fflush(stdout);
    assert(a.cpu_pct == 12 && a.cpu_peak_pct == 100);
    cpus(2, 1, 0);
    a = smart_sample_read(&s, 7000, 3, 1, 0, 0);
    assert(a.cpu_pct == 0 && a.cpu_peak_pct == 0);
    cpus(3, 1, 1);
    a = smart_sample_read(&s, 10000, 3, 1, 0, 0);
    assert(a.cpu_peak_pct == 0); /* reset core cannot create a utilization burst */
    (void)smart_sample_read(&s, 13000, 3, 0, 0, 0);
    cpus(4, 1, 0);
    a = smart_sample_read(&s, 16000, 3, 1, 0, 0);
    assert(a.cpu_pct == -1 && a.cpu_peak_pct == -1);
    weighted_pressure();
    thermal_and_supply();
    assert(unlink(KTU_SMART_PROC_STAT) == 0);
    puts("PASS: sampling peak counters, iowait, reset/hotplug and sleep warm-up");
}
