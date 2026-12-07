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
    assert(unlink(KTU_SMART_PROC_STAT) == 0);
    puts("PASS: sampling peak counters, iowait, reset/hotplug and sleep warm-up");
}
