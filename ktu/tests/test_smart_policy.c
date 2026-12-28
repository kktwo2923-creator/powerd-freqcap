/* SPDX-License-Identifier: MIT
 * Deterministic Kin+ABS policy regression; no device/sysfs access.
 */
#include "../src/smart_policy.h"
#include <stdio.h>
#include <string.h>

static int failures;
static const char *test_name;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s: %s\n", \
    __FILE__, __LINE__, test_name, #x); ++failures; } } while (0)
#define RUN(x) do { test_name = #x; x(); } while (0)

static struct smart_sample sample(void)
{
    return (struct smart_sample){.ms = 1000, .epoch = 1760000000,
        .interval_sec = 5, .bucket = 6, .cpu_pct = 0, .cpu_peak_pct = -1, .gpu_pct = 0,
        .soc_mc = 40000, .skin_mc = -1, .battery_pct = 70,
        .cpu_weighted_pct = -1, .cpu_psi_pct = -1,
        .discharging = 1, .screen_on = 1};
}
static void reset(struct smart_policy *p)
{
    memset(p, 0, sizeof *p);
    smart_policy_reset(p);
}
static struct smart_decision step(struct smart_policy *p, struct smart_sample *s, int seconds)
{
    s->ms += (int64_t)seconds * 1000;
    s->epoch += seconds;
    return smart_policy_tick(p, s);
}

static void states_warmup_and_thermal(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    CHECK(smart_policy_tick(&p, &s).state == SMART_LIGHT_IDLE);
    s.cpu_pct = 65;
    CHECK(step(&p, &s, 5).state == SMART_LIGHT_IDLE);
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    s.cpu_pct = 95;
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    CHECK(step(&p, &s, 5).state == SMART_HEAVY);
    s.soc_mc = 54000;
    CHECK(step(&p, &s, 5).state == SMART_HEAVY);
    for (int i = 0; i < 4; ++i) (void)step(&p, &s, 5);
    CHECK(p.state == SMART_SUSTAINED); /* 45 s warm-up plus hysteresis */
    s.soc_mc = 60000; s.cpu_pct = s.gpu_pct = -1;
    CHECK(step(&p, &s, 5).state == SMART_SUSTAINED); /* hard thermal veto */
    CHECK(strcmp(smart_state_name(p.state), "sustained") == 0);
}

static void cooldown_and_dwell(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    s.cpu_pct = 95;
    (void)smart_policy_tick(&p, &s);
    s.soc_mc = 60000;
    CHECK(step(&p, &s, 5).state == SMART_SUSTAINED);
    s.soc_mc = 50000; s.cpu_pct = 0;
    for (int i = 0; i < 20; ++i)
        CHECK(step(&p, &s, 5).state == SMART_SUSTAINED); /* 180 s hot hold */
    s.soc_mc = 40000;
    CHECK(step(&p, &s, 5).state != SMART_SUSTAINED);
    s.cpu_pct = 95;
    for (int i = 0; i < 5; ++i) (void)step(&p, &s, 5);
    CHECK(p.state == SMART_HEAVY);
    s.cpu_pct = 0;
    CHECK(step(&p, &s, 5).state == SMART_HEAVY);
    for (int i = 0; i < 10; ++i) (void)step(&p, &s, 5);
    CHECK(p.state != SMART_HEAVY);
}

static void gpu_sleep_game_exempt(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    s.cpu_pct = 55; s.gpu_pct = 90;
    CHECK(smart_policy_tick(&p, &s).state == SMART_MODERATE);
    for (int i = 0; i < 3; ++i) (void)step(&p, &s, 5);
    CHECK(p.state == SMART_HEAVY);
    s.game = 1;
    CHECK(step(&p, &s, 5).state == SMART_GAMING);
    CHECK(p.session.ticks == 0);
    s.game = 0; s.cpu_pct = -1;
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    s.game = s.exempt = 1;
    CHECK(step(&p, &s, 5).state == SMART_EXEMPT);
    s.game = s.exempt = 0; s.cpu_pct = s.gpu_pct = 0; s.screen_on = 0;
    CHECK(step(&p, &s, 5).state == SMART_DEEP_IDLE);
    s.screen_on = 1;
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    CHECK(smart_cap_khz(SMART_GAMING, 500, 0, 3, 2200000) == 2200000UL);
    CHECK(smart_cap_khz(SMART_EXEMPT, 500, 0, 3, 2200000) == 2200000UL);
}

static void session_trust(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    (void)smart_policy_tick(&p, &s);
    for (int i = 0; i < 11; ++i) (void)step(&p, &s, 5);
    s.screen_on = 0; (void)step(&p, &s, 5);
    CHECK(!p.model_dirty);
    CHECK(p.buckets[6].observations == 0); /* 55 s insufficient */
    reset(&p); s = sample();
    (void)smart_policy_tick(&p, &s);
    for (int i = 0; i < 13; ++i) (void)step(&p, &s, 5);
    s.screen_on = 0; (void)step(&p, &s, 5);
    CHECK(p.model_dirty);
    CHECK(p.buckets[6].observations == 25); /* cool daytime 65 s weight */
    CHECK(p.buckets[6].last_seen == s.epoch);
    reset(&p); s = sample();
    (void)smart_policy_tick(&p, &s);
    for (int i = 0; i < 360; ++i) (void)step(&p, &s, 5);
    CHECK(p.model_dirty); /* 1800 s learns without screen-off */
    CHECK(p.buckets[6].observations == 100);
    reset(&p); s = sample(); s.discharging = 0;
    (void)smart_policy_tick(&p, &s);
    for (int i = 0; i < 360; ++i) (void)step(&p, &s, 5);
    s.screen_on = 0; (void)step(&p, &s, 5);
    CHECK(!p.model_dirty);
}

static void model_roundtrip_and_bucket(void)
{
    struct smart_policy p, restored;
    char text[SMART_MODEL_BUFFER];
    reset(&p);
    for (int i = 0; i < SMART_BUCKETS; ++i) {
        p.buckets[i].alpha = 200 + 60 * i;
        p.buckets[i].observations = 1 + 250 * i;
        p.buckets[i].last_seen = 1760000000 + i;
    }
    CHECK(smart_model_encode(&p, text, sizeof text) > 0);
    reset(&restored);
    CHECK(smart_model_decode(&restored, text) == 0);
    CHECK(memcmp(p.buckets, restored.buckets, sizeof p.buckets) == 0);
    CHECK(smart_model_encode(&p, text, 8) == -1);
    text[0] = 'X';
    CHECK(smart_model_decode(&restored, text) == -1);
    CHECK(memcmp(p.buckets, restored.buckets, sizeof p.buckets) == 0);
    CHECK(smart_bucket_id(0, 1) == 0);
    CHECK(smart_bucket_id(0, 0) == 1);
    CHECK(smart_bucket_id(6, 2) == 2);
    CHECK(smart_bucket_id(9, 2) == 4);
    CHECK(smart_bucket_id(12, 2) == 6);
    CHECK(smart_bucket_id(17, 2) == 8);
    CHECK(smart_bucket_id(21, 6) == 11);
    CHECK(smart_bucket_id(24, 1) == -1);
    CHECK(smart_bucket_id(12, 7) == -1);
}

static void gaps_unknown_sensors_and_battery(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    s.cpu_pct = s.gpu_pct = s.soc_mc = s.skin_mc = -1;
    CHECK(smart_policy_tick(&p, &s).state == SMART_WAITING);
    CHECK(step(&p, &s, 5).state == SMART_WAITING);
    s.soc_mc = 60000;
    CHECK(step(&p, &s, 5).state == SMART_SUSTAINED);
    CHECK(p.session.ticks == 0); /* absent utilization must not be learned */
    s.soc_mc = -1; s.cpu_pct = 0;
    CHECK(step(&p, &s, 20).state == SMART_LIGHT_IDLE);
    CHECK(p.session.measured_ms == 0); /* clock gap resets session */
    reset(&p); s = sample();
    s.skin_mc = 43000; s.soc_mc = -1;
    CHECK(smart_policy_tick(&p, &s).state == SMART_SUSTAINED);
    s.skin_mc = s.soc_mc = -1; s.cpu_pct = s.gpu_pct = -1;
    CHECK(step(&p, &s, 5).state == SMART_WAITING);
    reset(&p); s = sample(); s.battery_pct = 20;
    CHECK(smart_policy_tick(&p, &s).alpha >= 800);
    s.battery_pct = 10;
    CHECK(step(&p, &s, 5).alpha == 900);
    s.battery_pct = -1;
    CHECK(step(&p, &s, 5).alpha == 800); /* retain low, do not invent critical */
    s.discharging = 0;
    CHECK(step(&p, &s, 30).alpha == 800); /* gap and unknown power are not charging */
    s.battery_pct = 39;
    CHECK(step(&p, &s, 5).alpha == 800);
    s.battery_pct = 40;
    CHECK(step(&p, &s, 5).alpha == 500);
    s.battery_pct = 20; s.discharging = 1;
    CHECK(step(&p, &s, 5).alpha == 800);
    s.battery_pct = -1; s.discharging = 0; s.charging = 1;
    CHECK(step(&p, &s, 5).alpha == 500);
    s.charging = 0; s.discharging = 1;
    CHECK(step(&p, &s, 5).alpha == 500);
}

static void caps_and_mode_reset(void)
{
    static const unsigned long hardware[] = {
        800000UL, 1300000UL, 2200000UL, 3300000UL, 4000000UL
    };
    for (int alpha = 0; alpha <= 1000; alpha += 250)
        for (int count = 1; count <= 4; ++count)
            for (int rank = 0; rank < count; ++rank)
                for (unsigned int k = 0;
                     k < sizeof hardware / sizeof hardware[0]; ++k) {
                    unsigned long hw = hardware[k];
                    unsigned long deep = smart_cap_khz(SMART_DEEP_IDLE, alpha, rank, count, hw);
                    unsigned long light = smart_cap_khz(SMART_LIGHT_IDLE, alpha, rank, count, hw);
                    unsigned long moderate = smart_cap_khz(SMART_MODERATE, alpha, rank, count, hw);
                    unsigned long heavy = smart_cap_khz(SMART_HEAVY, alpha, rank, count, hw);
                    unsigned long sustained = smart_cap_khz(SMART_SUSTAINED, alpha, rank, count, hw);
                    CHECK(deep > 0 && deep <= hw);
                    CHECK(deep <= light && light <= moderate);
                    CHECK(moderate <= heavy && heavy <= hw);
                    CHECK(sustained > 0 && sustained <= heavy);
                }
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    p.buckets[6] = (struct smart_bucket){900, 1600, s.epoch};
    CHECK(smart_policy_tick(&p, &s).alpha == 900);
    s.cpu_pct = 95;
    for (int i = 0; i < 4; ++i) (void)step(&p, &s, 5);
    CHECK(p.state == SMART_HEAVY);
    smart_policy_reset(&p); /* runtime mode change resets transient FSM only */
    CHECK(p.state == SMART_WAITING);
    CHECK(p.session.ticks == 0);
    CHECK(p.buckets[6].alpha == 900);
    s.cpu_pct = 0;
    CHECK(step(&p, &s, 5).state == SMART_LIGHT_IDLE);
    CHECK(smart_cap_khz(SMART_WAITING, 500, 0, 3, 2200000) == 2200000UL);
}

static void single_core_and_thermal_anchor(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    struct smart_decision d = smart_policy_tick(&p, &s);
    unsigned long idle = smart_decision_cap_khz(&d, 1, 2, 4396800);
    s.soc_mc = 85000;
    d = step(&p, &s, 5);
    CHECK(d.state == SMART_SUSTAINED && d.hot_anchor == SMART_LIGHT_IDLE);
    unsigned long hot = smart_decision_cap_khz(&d, 1, 2, 4396800);
    CHECK(hot <= idle);
    s.soc_mc = 50000;
    d = step(&p, &s, 5);
    CHECK(d.state == SMART_SUSTAINED && d.alpha >= 700);
    CHECK(smart_decision_cap_khz(&d, 1, 2, 4396800) <= hot);
    reset(&p); s = sample();
    CHECK(smart_policy_tick(&p, &s).state == SMART_LIGHT_IDLE);
    s.cpu_pct = 12; s.cpu_peak_pct = 100;
    (void)step(&p, &s, 5);
    CHECK(step(&p, &s, 5).state == SMART_MODERATE);
    for (int i = 0; i < 6; ++i) CHECK(step(&p, &s, 5).state == SMART_MODERATE);
}

static void learning_gaps_and_switch(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    (void)smart_policy_tick(&p, &s);
    for (int i = 0; i < 8; ++i) (void)step(&p, &s, 5);
    s.skip_learning = 1;
    CHECK(step(&p, &s, 5).state != SMART_EXEMPT);
    CHECK(p.session.measured_ms == 40000);
    s.skip_learning = 0;
    for (int i = 0; i < 7; ++i) (void)step(&p, &s, 5);
    CHECK(p.session.measured_ms == 70000);
    s.bucket = 8;
    (void)step(&p, &s, 5);
    CHECK(p.model_dirty && p.buckets[6].observations == 25 && p.session.bucket == 8);
    p.buckets[8] = (struct smart_bucket){900, 1600, s.epoch};
    CHECK(step(&p, &s, 5).alpha == 900);
    s.learning_off = 1;
    struct smart_decision d = step(&p, &s, 5);
    CHECK(d.alpha == 500 && d.bucket == -1 && p.session.ticks == 0 && p.buckets[8].alpha == 900);
    s.soc_mc = 85000;
    d = step(&p, &s, 5);
    CHECK(d.state == SMART_SUSTAINED && d.alpha >= 700);
}

static void kin_weighted_queue_and_thermal(void)
{
    struct smart_policy p;
    struct smart_sample s = sample();
    reset(&p);
    s.cpu_pct = 50; s.cpu_weighted_pct = 68; s.cpu_peak_pct = 80;
    CHECK(smart_policy_tick(&p, &s).state == SMART_MODERATE);
    reset(&p); s.cpu_weighted_pct = 32;
    CHECK(step(&p, &s, 3).state == SMART_LIGHT_IDLE);
    s.cpu_psi_pct = 90; s.cpu_weighted_pct = 44;
    for (int i = 0; i < 6; ++i) CHECK(step(&p, &s, 3).state == SMART_LIGHT_IDLE);
    s.cpu_weighted_pct = 45;
    CHECK(step(&p, &s, 3).state == SMART_LIGHT_IDLE);
    CHECK(step(&p, &s, 3).state == SMART_HEAVY);
    reset(&p); s.cpu_weighted_pct = -1; s.cpu_psi_pct = -1; s.cpu_pct = 65;
    CHECK(step(&p, &s, 3).state == SMART_MODERATE);
    s.soc_mc = 55000;
    CHECK(step(&p, &s, 3).alpha == 575);
    for (int i = 0; i < 14; ++i) (void)step(&p, &s, 3);
    s.cpu_pct = 95;
    CHECK(step(&p, &s, 3).state == SMART_MODERATE);
    CHECK(step(&p, &s, 3).state == SMART_SUSTAINED);
    reset(&p); s.cpu_pct = 12; s.cpu_peak_pct = 15; s.skin_mc = 29000; s.soc_mc = 85000;
    CHECK(step(&p, &s, 3).state == SMART_SUSTAINED);
    s.game = 1;
    CHECK(step(&p, &s, 3).state == SMART_GAMING);
    s.game = 0; s.screen_on = 0;
    CHECK(step(&p, &s, 3).state == SMART_DEEP_IDLE);
}

int main(void)
{
    RUN(kin_weighted_queue_and_thermal);
    RUN(single_core_and_thermal_anchor);
    RUN(learning_gaps_and_switch);
    RUN(states_warmup_and_thermal);
    RUN(cooldown_and_dwell);
    RUN(gpu_sleep_game_exempt);
    RUN(session_trust);
    RUN(model_roundtrip_and_bucket);
    RUN(gaps_unknown_sensors_and_battery);
    RUN(caps_and_mode_reset);
    if (failures) fprintf(stderr, "%d smart-policy checks failed\n", failures);
    else puts("smart-policy checks passed");
    return failures ? 1 : 0;
}
