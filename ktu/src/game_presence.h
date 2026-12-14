/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_GAME_PRESENCE_H
#define KTU_GAME_PRESENCE_H

#include <stdbool.h>
#include <sys/types.h>

typedef bool (*game_match_fn)(const char *pkg, void *context);

struct game_presence {
    pid_t pid;
    unsigned long long start;
    char pkg[256];
    /* CLOCK_MONOTONIC milliseconds: only negative scans have a short cache. */
    long long next_scan_ms;
};

/* Single-reader, no forks. A positive result is verified on every call;
 * reread the process identity, name and importance before granting exemption.
 * The returned pointer is owned by the tracker and only valid until its next use. */
const char *game_presence_update(struct game_presence *p, const char *proc_root,
                                 long long now_ms, game_match_fn matches, void *context);

#endif
