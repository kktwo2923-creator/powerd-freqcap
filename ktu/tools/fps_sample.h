/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_FPS_SAMPLE_H
#define KTU_FPS_SAMPLE_H

#include "fps_probe.h"

#define FPS_MIN_SAMPLES 3
#define FPS_HIST 256

struct fps_result {
    pid_t tid;
    unsigned int samples;
    uint64_t events, avg_us, p95_us;
    double fps;
};

/* The CLI groups intervals per TID; it never mixes different threads. */
struct fps_stats;
struct fps_stats *fps_stats_new(void);
void fps_stats_free(struct fps_stats *s);
void fps_stats_reset(struct fps_stats *s);
void fps_stats_event(void *s, pid_t tid, uint64_t ns);
void fps_stats_window(struct fps_stats *s, struct fps_result *out);

struct fps_status { int dirfd, lockfd; const char *path; char *storage, *name; };
int fps_status_open(struct fps_status *s, const char *path);
int fps_status_write(const struct fps_status *s, pid_t target, const char *backend,
                     const char *state, const struct fps_result *r);
void fps_status_close(struct fps_status *s);

#endif
