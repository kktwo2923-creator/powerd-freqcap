/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_SMART_SAMPLE_H
#define KTU_SMART_SAMPLE_H
#include "smart_policy.h"
#define SMART_MAX_THERMAL 24
#define SMART_PATH 256
struct smart_sensor { char path[SMART_PATH]; int kind; };
struct smart_sampler {
    unsigned long long cpu[8];
    int cpu_valid;
    struct smart_sensor sensors[SMART_MAX_THERMAL];
    unsigned int sensor_count;
    char gpu_load[SMART_PATH];
    int64_t next_scan;
};
struct smart_sample smart_sample_read(struct smart_sampler *s, int64_t ms, int interval_sec,
                                      int screen_on, int game, int exempt);
#endif
