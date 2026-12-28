/* SPDX-License-Identifier: MIT */
#ifndef KTU_SMART_POLICY_H
#define KTU_SMART_POLICY_H

#include <stddef.h>
#include <stdint.h>

#define SMART_BUCKETS 12
#define SMART_MODEL_BUFFER 1024

enum smart_state {
    SMART_WAITING, SMART_DEEP_IDLE, SMART_LIGHT_IDLE, SMART_MODERATE,
    SMART_HEAVY, SMART_SUSTAINED, SMART_GAMING, SMART_EXEMPT
};

struct smart_sample {
    int64_t ms, epoch;
    int interval_sec;
    int bucket;            /* 6 local dayparts × weekday/weekend, or -1 */
    int cpu_pct, cpu_peak_pct, gpu_pct, soc_mc, skin_mc, battery_pct; /* -1 = unavailable */
    int cpu_weighted_pct, cpu_psi_pct; /* -1 if unavailable; raw average remains independent. */
    int discharging, charging; /* Both false means unknown, never a charging edge. */
    int screen_on, game, exempt;
    int skip_learning;     /* Ambiguous foreground: observe load without training. */
    int learning_off;      /* User override; also do not use saved alpha. */
};

struct smart_bucket { int alpha, observations; int64_t last_seen; };
struct smart_policy {
    struct smart_bucket buckets[SMART_BUCKETS];
    enum smart_state state, pending, hot_anchor;
    int pending_count, busy_est, hot_alpha_floor, last_alpha;
    int64_t entered, last_tick, wake;
    struct {
        int bucket, ticks, thermal_hit, hottest, max_skin, start_battery, last_battery;
        int64_t measured_ms, heavy_ms, gap_ms, epoch;
    } session;
    int battery_low;
    int model_dirty;
};
struct smart_decision {
    enum smart_state state;
    int alpha, confidence, bucket;
    enum smart_state hot_anchor;
};

void smart_policy_reset(struct smart_policy *p);
struct smart_decision smart_policy_tick(struct smart_policy *p, const struct smart_sample *m);
const char *smart_state_name(enum smart_state s);
/* Upper envelope only; hardware-bound absolute target, before snapping. */
unsigned long smart_cap_khz(enum smart_state state, int alpha, int rank, int count, unsigned long hw);
unsigned long smart_decision_cap_khz(const struct smart_decision *d, int rank, int count, unsigned long hw);
int smart_bucket_id(int hour, int weekday);
int smart_model_decode(struct smart_policy *p, const char *text);
int smart_model_encode(const struct smart_policy *p, char *buf, size_t n);

#endif
