/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_ENERGY_PLAN_H
#define KTU_ENERGY_PLAN_H
#include <stdbool.h>
#include <stdint.h>
#include "smart_policy.h"

/* Reference points are not cpufreq requests. No model = no EM reference. */
enum em_tier { EM_ECO, EM_BALANCED, EM_PERF, EM_FAST, EM_TIERS };
enum em_mode { EM_OFF, EM_OBSERVE, EM_APPLY, EM_COMPAT, EM_AUTO };
#define EM_AUTO_SAMPLES 3
enum em_result { EM_MISSING, EM_BAD_TABLE, EM_BAD_DOMAIN, EM_BAD_POINT, EM_READY };
enum em_abi { EM_ABI_UNKNOWN, EM_ABI_MODERN, EM_ABI_61, EM_ABI_LEGACY };
enum em_capacity_source { EM_CAP_NATIVE, EM_CAP_CPU_CAPACITY };
#define EM_MAX_POINTS 64
#define EM_MAX_STATES 128
struct em_point { unsigned long khz; uint32_t perf, skip, uw; uint64_t cost; };
struct em_curve {
    struct em_point point[EM_MAX_POINTS];
    unsigned long reference[EM_TIERS];
    uint64_t em_max_khz;
    uint32_t capacity_scale;
    int count, usable;
    enum em_result status;
    enum em_abi abi;
    enum em_capacity_source capacity_source;
};

/* cpu_root/cpufreq/policyN is kernel sysfs. The model is only read from
 * an existing debugfs; no mount, no node writes and no shell execution. */
int em_open_root(void);
void em_load(struct em_curve *c, int root, const char *cpu_root, int id,
             const unsigned long *frequencies, int n, unsigned long maximum);
void em_print_policy(const struct em_curve *c, int id);
const char *em_mode_name(enum em_mode mode);
const char *em_abi_name(enum em_abi abi);
/* Pure decision: compare just one lower OPP to the existing SMART ceiling. */
unsigned long em_suggest(const struct em_curve *c, unsigned long base, enum smart_state state);

/* Explicit no-model fallback only. Verify the regular set in the same
 * window and pass the original SMART ceiling, never a previous suggestion. */
bool em_regular_verified(const char *cpu_root, int id, const unsigned long *frequencies,
                         int n, unsigned long maximum);
unsigned long em_compat_suggest(const unsigned long *freqs, int n, unsigned long base,
                                enum smart_state state);

/* Require continuous evidence from a verified foreground. */
struct em_window {
    char package[256];
    int64_t last_ms;
    unsigned int generation;
    int streak;
};
enum em_action { EM_BYPASS, EM_COMPARE, EM_HOLD };
enum em_action em_gate(struct em_window *w, const struct smart_sample *s,
                       enum smart_state state, const char *fg, unsigned int generation);
#endif
