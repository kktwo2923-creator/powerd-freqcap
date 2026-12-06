/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_FPS_PROBE_H
#define KTU_FPS_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define FPS_MAX_THREADS 1024
#define FPS_MAX_SYM 16
#define FPS_DEFAULT_LIB "/system/lib64/libgui.so"

struct fps_symbol { char name[256]; uint64_t off; int score; };
int fps_symbols(const char *path, struct fps_symbol *out, int max);

/* A held proc directory identifies the original process, not a reused PID. */
int fps_proc_open(pid_t pid);
int fps_tids(int procfd, pid_t *out, size_t max);
int fps_has_tid(int procfd, pid_t tid);
int fps_libgui(int procfd, char *out, size_t cap);

typedef void (*fps_event)(void *ctx, pid_t tid, uint64_t ns);

struct fps_trace;
struct fps_trace *fps_trace_open(int procfd, const char *path, uint64_t off);
int fps_trace_drain(struct fps_trace *t, fps_event event, void *ctx);
int fps_trace_refresh(struct fps_trace *t);
void fps_trace_close(struct fps_trace *t);

struct fps_bpf;
struct fps_bpf *fps_bpf_open(pid_t pid, int procfd, const char *path, uint64_t off);
int fps_bpf_drain(struct fps_bpf *b, fps_event event, void *ctx);
int fps_bpf_refresh(struct fps_bpf *b);
void fps_bpf_close(struct fps_bpf *b);

#endif
