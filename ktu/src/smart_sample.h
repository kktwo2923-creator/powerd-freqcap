/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_SMART_SAMPLE_H
#define KTU_SMART_SAMPLE_H
#include "smart_policy.h"
#define SMART_MAX_THERMAL 24
#define SMART_PATH 256
#define SMART_MAX_CPUS 64
struct smart_sensor { char path[SMART_PATH]; int kind, priority; };
struct smart_cpu_counter { uint64_t fields[8]; int valid; };
struct smart_sampler {
    struct smart_cpu_counter cpu;
    struct smart_cpu_counter cores[SMART_MAX_CPUS];
    int64_t last_cpu_ms;
    int capacity[SMART_MAX_CPUS]; /* Static weights, retried on sensor rediscovery. */
    uint64_t previous_online;
    struct smart_sensor sensors[SMART_MAX_THERMAL];
    unsigned int sensor_count;
    char gpu_load[SMART_PATH];
    int64_t next_scan;
};
struct smart_sample smart_sample_read(struct smart_sampler *s, int64_t ms, int interval_sec,
                                      int screen_on, int game, int exempt);
#endif
