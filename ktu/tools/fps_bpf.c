/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "fps_probe.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/bpf.h>
#include <linux/perf_event.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define RING_BYTES (64U * 1024U)
#define RECORD_HEADER 8U
#define RING_BUSY (UINT32_C(1) << 31)
#define RING_DISCARD (UINT32_C(1) << 30)

struct sample { uint64_t ns, pid_tid; };
struct fps_bpf {
    pid_t pid;
    int procfd, mapfd, progfd, eventfd;
    size_t page, size;
    uint64_t *consumer, *producer;
    const unsigned char *data;
};

/* The probe reads no user registers or app memory. Its only output is the
 * timestamp and thread identity, and only for the requested thread group. */
#define I(op, dst, src, jump, val) \
    { .code = (op), .dst_reg = (dst), .src_reg = (src), .off = (jump), .imm = (val) }
static int program_load(int mapfd, pid_t pid)
{
    const struct bpf_insn code[] = {
        I(BPF_JMP | BPF_CALL, 0, 0, 0, BPF_FUNC_get_current_pid_tgid),
        I(BPF_ALU64 | BPF_MOV | BPF_X, 7, 0, 0, 0),
        I(BPF_ALU64 | BPF_RSH | BPF_K, 0, 0, 0, 32),
        I(BPF_JMP | BPF_JNE | BPF_K, 0, 0, 13, pid),
        I(BPF_LD | BPF_DW | BPF_IMM, 1, BPF_PSEUDO_MAP_FD, 0, mapfd),
        I(0, 0, 0, 0, 0),
        I(BPF_ALU64 | BPF_MOV | BPF_K, 2, 0, 0, sizeof(struct sample)),
        I(BPF_ALU64 | BPF_MOV | BPF_K, 3, 0, 0, 0),
        I(BPF_JMP | BPF_CALL, 0, 0, 0, BPF_FUNC_ringbuf_reserve),
        I(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 7, 0),
        I(BPF_ALU64 | BPF_MOV | BPF_X, 6, 0, 0, 0),
        I(BPF_JMP | BPF_CALL, 0, 0, 0, BPF_FUNC_ktime_get_ns),
        I(BPF_STX | BPF_MEM | BPF_DW, 6, 0, 0, 0),
        I(BPF_STX | BPF_MEM | BPF_DW, 6, 7, 8, 0),
        I(BPF_ALU64 | BPF_MOV | BPF_X, 1, 6, 0, 0),
        I(BPF_ALU64 | BPF_MOV | BPF_K, 2, 0, 0, 0),
        I(BPF_JMP | BPF_CALL, 0, 0, 0, BPF_FUNC_ringbuf_submit),
        I(BPF_ALU64 | BPF_MOV | BPF_K, 0, 0, 0, 0),
        I(BPF_JMP | BPF_EXIT, 0, 0, 0, 0),
    };
    union bpf_attr attr = {0};
    attr.prog_type = BPF_PROG_TYPE_KPROBE;
    attr.insn_cnt = sizeof code / sizeof code[0];
    attr.insns = (uintptr_t)code;
    attr.license = (uintptr_t)"GPL";
    return (int)syscall(SYS_bpf, BPF_PROG_LOAD, &attr, sizeof attr);
}
#undef I

static int read_type(void)
{
    FILE *f = fopen("/sys/bus/event_source/devices/uprobe/type", "r");
    if (!f) return -1;
    int type = 0;
    int ok = fscanf(f, "%d", &type);
    fclose(f);
    if (ok != 1 || type <= 0) { errno = ENOTSUP; return -1; }
    return type;
}

static int attach_process(const struct fps_bpf *b, int type, const char *path, uint64_t off)
{
    if (!fps_has_tid(b->procfd, b->pid)) { errno = ESRCH; return -1; }
    struct perf_event_attr a = {0};
    a.type = (uint32_t)type;
    a.size = sizeof a;
    a.disabled = 1;
    a.config1 = (uintptr_t)path;
    a.config2 = off;
    /* A uprobe observes the thread group's shared address space. Registering
     * it once per thread can run the same BPF program multiple times per call. */
    int fd = (int)syscall(SYS_perf_event_open, &a, b->pid, -1, -1, PERF_FLAG_FD_CLOEXEC);
    if (fd < 0) return -1;
    if (!fps_has_tid(b->procfd, b->pid)) errno = ESRCH;
    else if (!ioctl(fd, PERF_EVENT_IOC_SET_BPF, b->progfd) && !ioctl(fd, PERF_EVENT_IOC_ENABLE, 0))
        return fd;
    int err = errno;
    close(fd);
    errno = err;
    return -1;
}

int fps_bpf_refresh(struct fps_bpf *b)
{
    if (fps_has_tid(b->procfd, b->pid)) return 0;
    errno = ESRCH;
    return -1;
}

int fps_bpf_drain(struct fps_bpf *b, fps_event event, void *ctx)
{
    uint64_t c = __atomic_load_n(b->consumer, __ATOMIC_RELAXED);
    const uint64_t p = __atomic_load_n(b->producer, __ATOMIC_ACQUIRE);
    if (p - c > b->size || (c & 7U) || (p & 7U)) { errno = EPROTO; return -1; }
    while (c != p) {
        const unsigned char *record = b->data + (c & (b->size - 1));
        uint32_t len = __atomic_load_n((const uint32_t *)record, __ATOMIC_ACQUIRE);
        if (len & RING_BUSY) break; /* a reserved record has not been committed */
        const uint64_t step = (RECORD_HEADER + (uint64_t)(len & ~(RING_BUSY | RING_DISCARD)) + 7U) & ~UINT64_C(7);
        if (step > p - c) { errno = EPROTO; return -1; }
        if (!(len & RING_DISCARD) && len == sizeof(struct sample)) {
            struct sample s;
            memcpy(&s, record + RECORD_HEADER, sizeof s); /* double mapped at wrap */
            uint32_t id = (uint32_t)s.pid_tid;
            if (s.pid_tid >> 32 == (uint32_t)b->pid && id && id <= INT_MAX && s.ns)
                event(ctx, (pid_t)id, s.ns);
        }
        c += step;
        __atomic_store_n(b->consumer, c, __ATOMIC_RELEASE);
    }
    return 0;
}

void fps_bpf_close(struct fps_bpf *b)
{
    if (!b) return;
    int err = errno;
    if (b->eventfd >= 0) close(b->eventfd);
    if (b->consumer) munmap(b->consumer, b->page);
    if (b->producer) munmap(b->producer, b->page + 2 * b->size);
    if (b->progfd >= 0) close(b->progfd);
    if (b->mapfd >= 0) close(b->mapfd);
    free(b);
    errno = err;
}

struct fps_bpf *fps_bpf_open(pid_t pid, int procfd, const char *path, uint64_t off)
{
    struct fps_bpf *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->mapfd = b->progfd = b->eventfd = -1;
    b->pid = pid;
    b->procfd = procfd;
    int type = read_type();
    if (type < 0) goto fail;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || RING_BYTES % (size_t)page) { errno = ENOTSUP; goto fail; }
    b->page = (size_t)page;
    b->size = RING_BYTES;
    union bpf_attr attr = {0};
    attr.map_type = BPF_MAP_TYPE_RINGBUF;
    attr.max_entries = (uint32_t)b->size;
    b->mapfd = (int)syscall(SYS_bpf, BPF_MAP_CREATE, &attr, sizeof attr);
    if (b->mapfd < 0) goto fail;
    b->progfd = program_load(b->mapfd, pid);
    if (b->progfd < 0) goto fail;
    void *consumer = mmap(NULL, b->page, PROT_READ | PROT_WRITE, MAP_SHARED, b->mapfd, 0);
    if (consumer == MAP_FAILED) goto fail;
    b->consumer = consumer;
    void *producer = mmap(NULL, b->page + 2 * b->size, PROT_READ, MAP_SHARED, b->mapfd, (off_t)b->page);
    if (producer == MAP_FAILED) goto fail;
    b->producer = producer;
    b->data = (const unsigned char *)producer + b->page;
    b->eventfd = attach_process(b, type, path, off);
    if (b->eventfd < 0) goto fail;
    return b;
fail:
    fps_bpf_close(b);
    return NULL;
}
