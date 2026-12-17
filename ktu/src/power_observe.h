/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_POWER_OBSERVE_H
#define KTU_POWER_OBSERVE_H
#include "smart_policy.h"
#include <stdbool.h>

/* No reference to a writable policy. Observations never feed em_suggest. */
#define PO_MAX 8
#define PO_STATES 128
struct po_domain {
    int id, count;
    const unsigned long *table;
    bool missing;
};
struct po_stat {
    uint32_t freq[PO_STATES];
    uint64_t time[PO_STATES];
    int n;
};
struct po_row {
    int khz[PO_MAX], cpu, peak, gpu, temp, uv, uw;
};
struct po_report {
    const char *state;
    int windows, latest_uw, policy, low_khz, high_khz, low_uw, high_uw;
};
struct po_ctx {
    struct po_report report;
    struct po_row rows[4];
    struct po_stat start[PO_MAX];
    char fg[256];
    int64_t first_ms, previous_ms, window_ms;
    unsigned generation, missing;
    int count, ids[PO_MAX], light, skin, temp, uv, full, start_charge, prev_charge;
    int changes, largest, samples, cpu_sum, peak_sum, gpu_sum, temp_sum, uv_sum;
    char panel_name[256];
    /* Display only. All live acquisition fields must precede recent. */
    struct po_report recent;
    int64_t recent_ms;
};
/* Initialize with {0} or po_clear(..., "off" / "model" / "reset"). */
void po_clear(struct po_ctx *c, const char *reason);
void po_tick(struct po_ctx *c, const struct smart_sample *s, const char *fg,
             unsigned generation, const struct po_domain *p, int n);
#endif
