/* SPDX-License-Identifier: MIT
 * AutoSystemBoost Smart Mode and FSM adaptation, Copyright (c) 2026 Dima Krylov.
 * Kin AutoFsm/AutoMode reference: wake/foreground handling, hysteresis, weighted
 * max-cap scaling and skin anchoring. See NOTICE.smart.md for exact sources.
 * This policy is pure: it never opens or changes a device node.
 */
#include "smart_policy.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define DAY_S 86400
#define THERM_ENTER 54000
#define THERM_EXIT 48000
#define THERM_VETO 60000
#define OBS_FULL 1600
#define OBS_MAX 4000

static int clamp(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }
static int max(int a, int b) { return a > b ? a : b; }

const char *smart_state_name(enum smart_state s)
{
    static const char *names[] = {"waiting", "deep_idle", "light_idle", "moderate", "heavy", "sustained", "gaming", "exempt"};
    return s >= SMART_WAITING && s <= SMART_EXEMPT ? names[s] : names[SMART_WAITING];
}

static void enter(struct smart_policy *p, enum smart_state state, int64_t ms)
{
    p->hot_anchor = state == SMART_SUSTAINED ? p->state : SMART_WAITING;
    p->hot_alpha_floor = state == SMART_SUSTAINED ? p->last_alpha : 0;
    p->state = p->pending = state;
    p->entered = ms;
    p->pending_count = 0;
}

void smart_policy_reset(struct smart_policy *p)
{
    enter(p, SMART_WAITING, 0);
    p->last_tick = p->wake = 0;
    p->busy_est = -1;
    p->battery_low = 0;
    p->last_alpha = 500;
    memset(&p->session, 0, sizeof p->session);
}

int smart_bucket_id(int hour, int weekday)
{
    if (hour < 0 || hour > 23 || weekday < 0 || weekday > 6) return -1;
    int daypart = hour < 6 ? 0 : hour < 9 ? 1 : hour < 12 ? 2 : hour < 17 ? 3 : hour < 21 ? 4 : 5;
    return daypart * 2 + (weekday == 0 || weekday == 6);
}

static int bucket_class(int i)
{
    int dp = i / 2;
    return dp == 0 || dp == 5 ? 0 : dp == 4 ? 2 : 1;
}

static int confidence(const struct smart_bucket *b, int64_t epoch)
{
    if (b->last_seen <= 0 || epoch < b->last_seen) return 0;
    int64_t days = (epoch - b->last_seen) / DAY_S;
    if (days > 37) return 0;
    int decay = days < 7 ? 100 : 100 - (int)((days - 7) * 70 / 30);
    return clamp(b->observations * 1000 / OBS_FULL, 0, 1000) * decay / 100;
}

static int resolve(const struct smart_policy *p, int bucket, int64_t epoch, int *conf)
{
    *conf = 0;
    if (bucket < 0 || bucket >= SMART_BUCKETS) return -1;
    int c[SMART_BUCKETS];
    for (int i = 0; i < SMART_BUCKETS; ++i) c[i] = confidence(&p->buckets[i], epoch);
    int other = bucket ^ 1, match = -1;
    if (c[bucket] >= 350) match = bucket;
    else if (c[other] >= 350 && c[other] > c[bucket]) match = other;
    else if (c[bucket] > 0 && c[bucket] >= c[other]) match = bucket;
    for (int level = 0; match < 0 && level < 2; ++level) {
        for (int i = 0; i < SMART_BUCKETS; ++i) {
            if (level == 0 && bucket_class(i) != bucket_class(bucket)) continue;
            if (c[i] >= 350 && (match < 0 || c[i] > c[match])) match = i;
        }
    }
    if (match >= 0) *conf = c[match];
    return match;
}

static int thermal_decision(const struct smart_sample *m)
{
    if (m->skin_mc < 5000 || m->skin_mc >= 70000) return m->soc_mc;
    int temp = m->skin_mc + 17000; /* Kin: 43 C skin corresponds to 60 C decision temp. */
    /* The local 85 C emergency guard always wins over a cool shell. */
    if (m->soc_mc >= 85000 && temp < THERM_VETO) return THERM_VETO;
    return temp;
}

static void finish_session(struct smart_policy *p, const struct smart_sample *m)
{
    int i = p->session.bucket;
    int64_t ms = p->session.measured_ms;
    if (i < 0 || i >= SMART_BUCKETS || m->epoch <= 0 || m->epoch < p->session.epoch ||
        ms < 60000 || p->session.ticks < 3) return;
    int dur = ms < 600000 ? 25 : ms < 1800000 ? 50 : ms < 5400000 ? 100 : 125;
    int cool = p->session.hottest > 0 && p->session.hottest < 55000 && p->session.ticks >= 5;
    int night = bucket_class(i) == 0;
    int weight = dur * (night ? 15 : cool ? 100 : 40) / 100;
    int dt = p->session.hottest >= 80000 ? 80 : p->session.hottest >= 70000 ? 40 : 0;
    if (p->session.thermal_hit) dt += p->session.max_skin > 0 && p->session.max_skin < 40000 ? 50 : 100;
    if (p->session.heavy_ms * 10 >= ms * 3) dt += 20;
    if (ms >= 600000 && p->session.start_battery >= 0 && p->session.last_battery >= 0 &&
        (p->session.start_battery - p->session.last_battery) * 3600000LL >= ms * 14) dt += 30;
    if (cool && !night) dt -= 60;
    struct smart_bucket *b = &p->buckets[i];
    b->alpha = clamp((b->observations ? b->alpha : 500) + dt * 80 / 1000, 0, 1000);
    b->observations = clamp(b->observations + weight, 0, OBS_MAX);
    b->last_seen = m->epoch;
    p->model_dirty = 1;
}

static void learn(struct smart_policy *p, const struct smart_sample *m, int temp, int64_t dt)
{
    if (m->learning_off || m->exempt || m->game || !m->discharging) {
        p->session.ticks = 0;
        return;
    }
    if (!m->screen_on) {
        if (p->session.ticks) finish_session(p, m);
        p->session.ticks = 0;
        return;
    }
    if (m->bucket < 0 || m->bucket >= SMART_BUCKETS || m->epoch <= 0 ||
        (p->session.ticks && m->epoch < p->session.epoch)) { p->session.ticks = 0; return; }
    if (p->session.ticks && p->session.bucket != m->bucket) {
        finish_session(p, m);
        p->session.ticks = 0;
    }
    /* Do not count missing signals. Brief app switches must not erase accumulated evidence. */
    if (m->skip_learning || temp <= 0 || (m->cpu_pct < 0 && m->cpu_peak_pct < 0 && m->gpu_pct < 0)) {
        if (p->session.ticks) {
            p->session.gap_ms += dt;
            if (p->session.gap_ms > 20000) p->session.ticks = 0;
        }
        return;
    }
    if (!p->session.ticks) {
        memset(&p->session, 0, sizeof p->session);
        p->session.bucket = m->bucket;
        p->session.start_battery = m->battery_pct;
        p->session.last_battery = -1;
    } else if (!p->session.gap_ms) {
        p->session.measured_ms += dt;
        if (p->state == SMART_SUSTAINED || p->state == SMART_HEAVY) p->session.heavy_ms += dt;
    }
    p->session.gap_ms = 0;
    p->session.epoch = m->epoch;
    if (p->session.ticks < 1000000) ++p->session.ticks;
    p->session.hottest = max(p->session.hottest, temp);
    p->session.max_skin = max(p->session.max_skin, m->skin_mc);
    if (m->battery_pct >= 0) p->session.last_battery = m->battery_pct;
    p->session.thermal_hit |= temp >= THERM_VETO;
    /* Long sessions are eligible without waiting for a future screen-off. */
    if (p->session.measured_ms >= 1800000) { finish_session(p, m); p->session.ticks = 0; }
}

static int64_t min_dwell(enum smart_state s)
{
    return s == SMART_HEAVY ? 8000 : s == SMART_SUSTAINED ? 24000 : s == SMART_GAMING ? 25000 : 0;
}

struct smart_decision smart_policy_tick(struct smart_policy *p, const struct smart_sample *m)
{
    int64_t dt = p->last_tick > 0 ? m->ms - p->last_tick : 0;
    int64_t max_gap = (int64_t)clamp(m->interval_sec, 1, 60) * 2000 + 5000;
    if (p->last_tick && (dt <= 0 || dt > max_gap)) {
        int low = p->battery_low;
        smart_policy_reset(p);
        p->battery_low = low; /* A discontinuity invalidates counters, not low battery. */
        dt = 0;
    }
    p->last_tick = m->ms;
    int temp = thermal_decision(m);
    learn(p, m, temp, dt);
    if (m->exempt || m->game || !m->screen_on) {
        enum smart_state state = m->exempt ? SMART_EXEMPT : m->game ? SMART_GAMING : SMART_DEEP_IDLE;
        if (p->state != state) enter(p, state, m->ms);
        p->busy_est = -1;
        p->wake = 0;
    } else if (m->cpu_pct < 0 && m->cpu_peak_pct < 0 && m->gpu_pct < 0 && temp < THERM_VETO) {
        /* Without useful signals, use the configured ordinary scene, not a guessed static cap. */
        enter(p, SMART_WAITING, m->ms);
        p->busy_est = -1;
        if (!p->wake) p->wake = m->ms;
    } else {
        if (!p->wake) p->wake = m->ms;
        /* Kin capacity-weighted demand with raw-average fallback. Only use
         * relative PSI to raise the estimate when there is real CPU work.
         * A peak or PSI alone is not a whole-device heavy load. */
        int demand = m->cpu_weighted_pct >= 0 && m->cpu_weighted_pct <= 100 ?
                     m->cpu_weighted_pct : m->cpu_pct;
        if (demand >= 45 && m->cpu_psi_pct <= 100) demand = max(demand, m->cpu_psi_pct);
        if (demand >= 0)
            p->busy_est = p->busy_est <= demand ? demand : (p->busy_est + demand) / 2;
        else p->busy_est = -1;
        int cpu = p->busy_est;
        int was_heavy = p->state == SMART_HEAVY || p->state == SMART_SUSTAINED;
        int was_mod = was_heavy || p->state == SMART_MODERATE;
        int gpu_heavy = m->gpu_pct >= (was_heavy ? 65 : 80);
        int heavy = cpu >= (was_heavy ? 70 : 80) || (gpu_heavy && cpu >= 50);
        /* A single busy thread is real demand, but not whole-device HEAVY. */
        int single_core = m->cpu_peak_pct >= (was_mod ? 72 : 88);
        int moderate = gpu_heavy || single_core || cpu >= (was_mod ? 45 : 60);
        int hot = temp >= THERM_VETO || (heavy && temp >= THERM_ENTER && m->ms - p->wake >= 45000);
        enum smart_state want = hot ? SMART_SUSTAINED : heavy ? SMART_HEAVY : moderate ? SMART_MODERATE : SMART_LIGHT_IDLE;
        if (temp >= THERM_VETO) {
            if (p->state != SMART_SUSTAINED) enter(p, SMART_SUSTAINED, m->ms);
        } else if (p->state == SMART_DEEP_IDLE || p->state == SMART_EXEMPT || p->state == SMART_GAMING || p->state == SMART_WAITING) {
            /* Wake/app transition gets a moderate seed; known gaming does not linger into other apps. */
            enter(p, (want == SMART_SUSTAINED || p->state == SMART_DEEP_IDLE || want > SMART_LIGHT_IDLE) ?
                     (want == SMART_SUSTAINED ? want : SMART_MODERATE) : SMART_LIGHT_IDLE, m->ms);
        } else if (want == p->state) {
            p->pending = want; p->pending_count = 0;
        } else {
            if (p->pending != want) { p->pending = want; p->pending_count = 0; }
            if (p->pending_count < 100) ++p->pending_count;
            int up = want > p->state;
            int window = up ? 2 : 5;
            /* Extra confirmation for the adjacent performance pair only.
             * Thermal entry must not pay the anti-flapping penalty. */
            if (p->state == SMART_MODERATE && want == SMART_HEAVY) window = 3;
            int64_t dwell = m->ms - p->entered;
            int hot_hold = p->state == SMART_SUSTAINED && !up && temp >= THERM_EXIT && dwell < 180000;
            if (p->pending_count >= window && !hot_hold && (up || dwell >= min_dwell(p->state)))
                enter(p, want, m->ms);
        }
    }
    int conf = 0;
    int i = m->learning_off || m->exempt || m->game ? -1 : resolve(p, m->bucket, m->epoch, &conf);
    int scale = conf < 350 ? 250 : conf < 650 ? 250 + (conf - 350) * 350 / 300 : 600 + (conf - 650) * 400 / 350;
    int alpha = i < 0 ? 500 : 500 + (p->buckets[i].alpha - 500) * scale / 1000;
    /* Kin BatteryPolicy: a missed capacity read does not mean recovery. */
    if (m->charging || (m->battery_pct >= 40 && m->battery_pct <= 100)) p->battery_low = 0;
    else if (m->battery_pct >= 0 && m->battery_pct <= 20) p->battery_low = 1;
    if (p->battery_low) alpha = max(alpha, m->battery_pct >= 0 && m->battery_pct <= 10 ? 900 : 800);
    /* A bounded thermal ramp, independent of learning. Hold its endpoint
     * above the veto so a hotter reading cannot undo the previous trim. */
    if (temp > 50000) alpha = clamp(alpha + 150 * clamp(temp - 50000, 0, 10000) / 10000, 0, 1000);
    if (temp >= THERM_VETO) alpha = max(alpha, 700);
    if (p->state == SMART_SUSTAINED) {
        p->hot_alpha_floor = max(p->hot_alpha_floor, alpha);
        alpha = p->hot_alpha_floor;
    }
    p->last_alpha = alpha;
    return (struct smart_decision){.state = p->state, .alpha = alpha, .confidence = conf,
        .bucket = i, .hot_anchor = p->hot_anchor};
}

static int interp(int low, int high, int t) { return low + (int)((int64_t)(high - low) * t / 1000); }

static unsigned long cap_for_state(enum smart_state s, int alpha, int rank, int count, unsigned long hw)
{
    static const int level[] = {1000, 0, 150, 450, 720, 620, 1000, 1000};
    if (s <= SMART_WAITING || s >= SMART_GAMING || hw == 0 || hw > 10000000) return hw;
    int topology = count < 2 ? 1000 : clamp(rank, 0, count - 1) * 1000 / (count - 1);
    int ref = interp(2035200, 3302400, topology);
    int lo = interp(interp(1190400, 1881600, topology), 921600, clamp(alpha, 0, 1000));
    int hi = interp(interp(2611200, 3974400, topology), interp(1670400, 1632000, topology), clamp(alpha, 0, 1000));
    int raw = interp(lo, hi, level[s]);
    int64_t scaled = (int64_t)raw * (int64_t)hw / ref;
    if (scaled > (int64_t)hw) scaled = (int64_t)hw;
    int weight = s == SMART_SUSTAINED ? 450 : level[s];
    int64_t target = raw + (scaled - raw) * weight / 1000;
    if (target > (int64_t)hw) target = (int64_t)hw;
    if (s == SMART_SUSTAINED) {
        /* Device-specific scaling may invert two envelopes; heat must not raise the cap. */
        unsigned long heavy_cap = cap_for_state(SMART_HEAVY, alpha, rank, count, hw);
        if ((unsigned long)target > heavy_cap) target = (int64_t)heavy_cap;
    }
    return (unsigned long)target;
}

unsigned long smart_cap_khz(enum smart_state s, int alpha, int rank, int count, unsigned long hw)
{
    unsigned long target = cap_for_state(s, alpha, rank, count, hw);
    if (s > SMART_DEEP_IDLE && s <= SMART_HEAVY) {
        unsigned long prev = cap_for_state((enum smart_state)(s - 1), alpha, rank, count, hw);
        if (prev > target) target = prev;
        /* The weighted hardware scaling is not guaranteed to be monotone at
         * small HW maxima. Keep the six-state performance ladder ordered. */
        if (s >= SMART_MODERATE) {
            unsigned long deep = cap_for_state(SMART_DEEP_IDLE, alpha, rank, count, hw);
            if (deep > target) target = deep;
        }
        if (s >= SMART_HEAVY) {
            unsigned long light = cap_for_state(SMART_LIGHT_IDLE, alpha, rank, count, hw);
            if (light > target) target = light;
        }
    }
    if (s == SMART_SUSTAINED) {
        unsigned long moderate = smart_cap_khz(SMART_MODERATE, alpha, rank, count, hw);
        if (target < moderate) target = moderate;
        unsigned long heavy = smart_cap_khz(SMART_HEAVY, alpha, rank, count, hw);
        if (target > heavy) target = heavy;
    }
    return target;
}

unsigned long smart_decision_cap_khz(const struct smart_decision *d, int rank, int count, unsigned long hw)
{
    unsigned long cap = smart_cap_khz(d->state, d->alpha, rank, count, hw);
    if (d->state == SMART_SUSTAINED && d->hot_anchor >= SMART_DEEP_IDLE && d->hot_anchor <= SMART_HEAVY) {
        unsigned long before = smart_cap_khz(d->hot_anchor, d->alpha, rank, count, hw);
        if (before < cap) cap = before;
    }
    return cap;
}

int smart_model_decode(struct smart_policy *p, const char *text)
{
    static const char header[] = "KTU-SMART1\n";
    if (strncmp(text, header, sizeof header - 1)) return -1;
    text += sizeof header - 1;
    struct smart_bucket read[SMART_BUCKETS] = {{0}};
    for (int i = 0; i < SMART_BUCKETS; ++i) {
        int id, a, obs, n = 0;
        int64_t stamp;
        if (sscanf(text, "%d %d %d %" SCNd64 "%n", &id, &a, &obs, &stamp, &n) != 4 ||
            n <= 0 || text[n] != '\n' || id != i || a < 0 || a > 1000 || obs < 0 || obs > OBS_MAX || stamp < 0)
            return -1;
        read[i] = (struct smart_bucket){a, obs, stamp};
        text += n + 1;
    }
    if (*text) return -1;
    memcpy(p->buckets, read, sizeof read);
    return 0;
}

int smart_model_encode(const struct smart_policy *p, char *buf, size_t n)
{
    int used = snprintf(buf, n, "KTU-SMART1\n");
    if (used < 0 || (size_t)used >= n) return -1;
    for (int i = 0; i < SMART_BUCKETS; ++i) {
        const struct smart_bucket *b = &p->buckets[i];
        int r = snprintf(buf + used, n - (size_t)used, "%d %d %d %" PRId64 "\n", i, b->observations ? b->alpha : 500,
                         b->observations, b->last_seen);
        if (r < 0 || (size_t)r >= n - (size_t)used) return -1;
        used += r;
    }
    return used;
}
