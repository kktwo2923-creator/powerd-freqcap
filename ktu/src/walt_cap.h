/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_WALT_CAP_H
#define KTU_WALT_CAP_H

#define WALT_CAP_MAX 8
#define WALT_CAP_CONTEXT 192

struct walt_cap_slot {
    unsigned int original, owned, pending;
};

struct walt_cap {
    char journal[512];
    char boot_id[37];
    char context[WALT_CAP_CONTEXT];
    struct walt_cap_slot slot[WALT_CAP_MAX];
    unsigned int yielded;
    int count;
};

/* Map each WALT cluster slot to an index in the supplied cpufreq policy list. */
int walt_cap_policy_order(const char *cpu_root, const int *policy_ids, int count, int *order);
/* Read the live vector without changing ledger ownership. Returns slot count,
 * or -1 with errno identifying a missing, inaccessible or malformed node. */
int walt_cap_read_live(const char *node, unsigned int values[WALT_CAP_MAX]);
int walt_cap_init(struct walt_cap *cap, const char *journal, const char *boot_id);
/* Targets are in kHz, in WALT cluster order. Zero releases that entry. NULL
 * releases all. Returns 1 on a verified write, 0 for no change, -1 on failure. */
int walt_cap_update(struct walt_cap *cap, const char *node,
                    const unsigned int *targets, int count, const char *context);

#endif
