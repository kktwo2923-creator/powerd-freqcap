// SPDX-License-Identifier: GPL-2.0
// ktufps: model-agnostic Android frame probe.
//
// Resolves the real queueBuffer implementation inside libgui.so by ELF symbol
// (queueBufferInternal / hook_queueBuffer / Surface::queueBuffer), then attaches
// an eBPF uprobe at its file offset. No hardcoded Android-version symbol table.
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <linux/bpf.h>
#include <linux/perf_event.h>

#ifndef __NR_bpf
#define __NR_bpf 280
#endif
#ifndef __NR_perf_event_open
#define __NR_perf_event_open 241
#endif
#ifndef PERF_FLAG_FD_CLOEXEC
#define PERF_FLAG_FD_CLOEXEC (1UL << 3)
#endif
#ifndef BPF_MAP_TYPE_RINGBUF
#define BPF_MAP_TYPE_RINGBUF 27
#endif

#define LIBGUI64 "/system/lib64/libgui.so"
#define MAX_SYM 64
#define MAX_FD 1024
#define RING_BYTES (1u << 20)

struct sym_cand {
    char name[256];
    uint64_t off;
    int score;
};

struct frame_evt {
    uint64_t ts;
    uint64_t buf;
    uint32_t pid;
    uint32_t pad;
};

struct tracefs_state {
    char root[160];
    char name[64];
    char pipe_path[300];
    char enable_path[360];
    char inst_dir[300];
    int fd;
    char buf[16384];
    size_t used;
    uint64_t last_ts;
};

static volatile sig_atomic_t g_stop;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* ---------- stats ---------- */

struct tracefs_state;
static uint64_t g_sum, g_cnt, g_events;
static int g_fds[MAX_FD], g_nfd;
static struct tracefs_state g_tf;
static int g_tf_on, g_tf_tried;

struct tf_slot { uint64_t key, last, sum; uint32_t cnt; uint32_t hist[256]; };
static struct tf_slot g_tf_slots[128];
static uint32_t g_hist[256];

static void sample_delta(uint64_t d)
{
    uint64_t ms = d / 1000000ULL;
    if (ms < 256) g_hist[ms]++;
    g_sum += d;
    g_cnt++;
}

/* ---------- ELF symbol resolution ---------- */

static int vaddr_to_off(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, uint64_t vaddr, uint64_t *off)
{
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (vaddr >= ph[i].p_vaddr && vaddr < ph[i].p_vaddr + ph[i].p_memsz) {
            *off = vaddr - ph[i].p_vaddr + ph[i].p_offset;
            return 0;
        }
    }
    return -1;
}

static int symbol_score(const char *n)
{
    if (strstr(n, "dequeueBuffer")) return 0;
    if (strstr(n, "queueBufferInternal")) return 100;
    if (strstr(n, "hook_queueBuffer")) return 95;
    /* Old NDK entry: Surface::queueBuffer(ANativeWindowBuffer*, int) */
    if (strstr(n, "_ZN7android7Surface11queueBufferEP19ANativeWindowBufferi")) return 90;
    if (strstr(n, "queueBuffer") && strstr(n, "7Surface")) return 80;
    return 0;
}

static int cmp_cand(const void *a, const void *b)
{
    const struct sym_cand *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    return x->off < y->off ? -1 : x->off > y->off;
}

static int find_candidates(const char *path, struct sym_cand *out, int max)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) { close(fd); return -1; }
    uint8_t *base = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (base == MAP_FAILED) return -1;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)base;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_shoff == 0 || eh->e_shnum == 0 ||
        eh->e_shoff + (uint64_t)eh->e_shnum * eh->e_shentsize > (uint64_t)st.st_size) {
        munmap(base, (size_t)st.st_size); return -1;
    }
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(base + eh->e_shoff);
    const Elf64_Phdr *ph = (const Elf64_Phdr *)(base + eh->e_phoff);
    int n = 0;
    for (int i = 0; i < eh->e_shnum && n < max; i++) {
        if (sh[i].sh_type != SHT_DYNSYM && sh[i].sh_type != SHT_SYMTAB) continue;
        if (sh[i].sh_link >= eh->e_shnum) continue;
        const Elf64_Shdr *strsh = &sh[sh[i].sh_link];
        if (sh[i].sh_offset + sh[i].sh_size > (uint64_t)st.st_size ||
            strsh->sh_offset + strsh->sh_size > (uint64_t)st.st_size) continue;
        const Elf64_Sym *syms = (const Elf64_Sym *)(base + sh[i].sh_offset);
        const char *strs = (const char *)(base + strsh->sh_offset);
        size_t count = sh[i].sh_size / sizeof(Elf64_Sym);
        for (size_t j = 0; j < count && n < max; j++) {
            if (syms[j].st_name == 0 || syms[j].st_name >= strsh->sh_size) continue;
            const char *name = strs + syms[j].st_name;
            int score = symbol_score(name);
            if (!score) continue;
            uint64_t off;
            if (vaddr_to_off(eh, ph, syms[j].st_value, &off) != 0) continue;
            snprintf(out[n].name, sizeof out[n].name, "%s", name);
            out[n].off = off;
            out[n].score = score;
            n++;
        }
    }
    munmap(base, (size_t)st.st_size);
    if (n <= 0) return -1;
    qsort(out, (size_t)n, sizeof out[0], cmp_cand);
    return n;
}

/* ---------- eBPF program ---------- */

static struct bpf_insn ins(uint8_t code, uint8_t dst, uint8_t src, int16_t off, int32_t imm)
{
    struct bpf_insn i = { .code = code, .dst_reg = dst, .src_reg = src, .off = off, .imm = imm };
    return i;
}

static int bpf_create_ringbuf(uint32_t bytes)
{
    union bpf_attr attr;
    memset(&attr, 0, sizeof attr);
    attr.map_type = BPF_MAP_TYPE_RINGBUF;
    attr.max_entries = bytes;
    return (int)syscall(__NR_bpf, BPF_MAP_CREATE, &attr, sizeof attr);
}

/* r1 = ctx (pt_regs); r8 = ctx->regs[1] = buffer ptr; emit {ts,buf,pid}. */
static int bpf_load_prog(int map_fd)
{
    struct bpf_insn p[] = {
        /*  0 */ ins(0x79, 8, 1, 8, 0),          /* r8 = *(u64 *)(r1 + 8) */
        /*  1 */ ins(0x18, 1, 1, 0, map_fd),     /* r1 = map_fd (ld_imm64) */
        /*  2 */ ins(0x00, 0, 0, 0, 0),
        /*  3 */ ins(0xb7, 2, 0, 0, (int32_t)sizeof(struct frame_evt)),
        /*  4 */ ins(0xb7, 3, 0, 0, 0),
        /*  5 */ ins(0x85, 0, 0, 0, 131),        /* bpf_ringbuf_reserve */
        /*  6 */ ins(0x15, 0, 0, 10, 0),         /* if r0 == 0 goto exit */
        /*  7 */ ins(0xbf, 6, 0, 0, 0),          /* r6 = r0 */
        /*  8 */ ins(0x85, 0, 0, 0, 5),          /* bpf_ktime_get_ns */
        /*  9 */ ins(0xbf, 7, 0, 0, 0),          /* r7 = r0 */
        /* 10 */ ins(0x7b, 6, 7, 0, 0),          /* *(u64 *)(r6+0) = r7 */
        /* 11 */ ins(0x7b, 6, 8, 8, 0),          /* *(u64 *)(r6+8) = r8 */
        /* 12 */ ins(0x85, 0, 0, 0, 14),         /* get_current_pid_tgid */
        /* 13 */ ins(0x63, 6, 0, 16, 0),         /* *(u32 *)(r6+16) = r0 */
        /* 14 */ ins(0xbf, 1, 6, 0, 0),          /* r1 = r6 */
        /* 15 */ ins(0xb7, 2, 0, 0, 0),          /* r2 = 0 */
        /* 16 */ ins(0x85, 0, 0, 0, 132),        /* bpf_ringbuf_submit */
        /* 17 */ ins(0xb7, 0, 0, 0, 0),          /* r0 = 0 */
        /* 18 */ ins(0x95, 0, 0, 0, 0),          /* exit */
    };
    static char log[65536];
    union bpf_attr attr;
    memset(&attr, 0, sizeof attr);
    attr.prog_type = BPF_PROG_TYPE_KPROBE;
    attr.insn_cnt = sizeof p / sizeof p[0];
    attr.insns = (uint64_t)(uintptr_t)p;
    attr.license = (uint64_t)(uintptr_t)"GPL";
    attr.log_buf = (uint64_t)(uintptr_t)log;
    attr.log_size = sizeof log;
    attr.log_level = 1;
    int fd = (int)syscall(__NR_bpf, BPF_PROG_LOAD, &attr, sizeof attr);
    if (fd < 0 && log[0]) fprintf(stderr, "bpf verifier: %s\n", log);
    return fd;
}

static int read_int_file(const char *path, int def)
{
    char b[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return def;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return def;
    b[n] = 0;
    return atoi(b);
}

static int attach_one(pid_t tid, const char *path, uint64_t off, int prog_fd)
{
    int type = read_int_file("/sys/bus/event_source/devices/uprobe/type", 0);
    if (type <= 0) return -1;
    struct perf_event_attr pe;
    memset(&pe, 0, sizeof pe);
    pe.type = (uint32_t)type;
    pe.size = sizeof pe;
    pe.config1 = (uint64_t)(uintptr_t)path;
    pe.config2 = off;
    int fd = (int)syscall(__NR_perf_event_open, &pe, tid, -1, -1, PERF_FLAG_FD_CLOEXEC);
    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_SET_BPF, prog_fd) != 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* ---------- ring buffer ---------- */

struct ring {
    size_t page, size;
    volatile uint64_t *cons;
    volatile uint64_t *prod;
    uint8_t *data;
};

static int ring_open(struct ring *r, int fd, size_t max_entries)
{
    memset(r, 0, sizeof *r);
    r->page = (size_t)sysconf(_SC_PAGESIZE);
    r->size = max_entries;
    void *c = mmap(NULL, r->page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (c == MAP_FAILED) return -1;
    void *p = mmap(NULL, r->page + 2 * max_entries, PROT_READ, MAP_SHARED, fd, (off_t)r->page);
    if (p == MAP_FAILED) { munmap(c, r->page); return -1; }
    r->cons = c;
    r->prod = p;
    r->data = (uint8_t *)p + r->page;
    return 0;
}

static void ring_consume(struct ring *r)
{
    static struct { uint64_t buf, ts; } seen[512];
    uint64_t cons = *r->cons;
    uint64_t prod = *r->prod;
    if (prod == cons) return;
    __sync_synchronize();
    uint64_t mask = r->size - 1;
    while (cons < prod) {
        struct { uint32_t len; uint32_t pg_off; } *hdr =
            (void *)(r->data + (cons & mask));
        uint32_t len = hdr->len & ~0xC0000000u;
        if (!len || len < sizeof *hdr || len > r->size) break;
        if (len >= sizeof *hdr + sizeof(struct frame_evt)) {
            struct frame_evt ev;
            memcpy(&ev, (uint8_t *)hdr + sizeof *hdr, sizeof ev);
            g_events++;
            int hit = 0;
            for (int i = 0; i < 512; i++) {
                if (seen[i].ts && seen[i].buf == ev.buf) {
                    uint64_t d = ev.ts - seen[i].ts;
                    if (d > 1000000ULL && d < 200000000ULL) sample_delta(d);
                    seen[i].ts = ev.ts;
                    hit = 1;
                    break;
                }
            }
            if (!hit)
                for (int i = 0; i < 512; i++)
                    if (!seen[i].ts) { seen[i].buf = ev.buf; seen[i].ts = ev.ts; break; }
        }
        cons += len;
        __sync_synchronize();
        *r->cons = cons;
    }
}

static uint64_t perf_total(void)
{
    uint64_t total = 0;
    for (int i = 0; i < g_nfd; i++) {
        uint64_t v = 0;
        if (read(g_fds[i], &v, sizeof v) == (ssize_t)sizeof v) total += v;
    }
    return total;
}

static void print_stats(void)
{
    if (g_tf_on) {
        struct tf_slot *best = NULL;
        for (int i = 0; i < 128; i++)
            if (g_tf_slots[i].cnt && (!best || g_tf_slots[i].cnt > best->cnt)) best = &g_tf_slots[i];
        if (!best) {
            printf("fps=-- ev=%llu (no frame deltas)\n", (unsigned long long)g_events);
            fflush(stdout);
            g_events = 0;
            return;
        }
        uint64_t acc = 0, p95 = 0;
        for (int i = 0; i < 256; i++) {
            acc += best->hist[i];
            if (!p95 && acc * 100 >= best->cnt * 95) p95 = (uint64_t)i;
        }
        printf("fps=%.1f ev=%llu avg=%.2fms p95=%llums tid=%llu\n",
               1e9 / ((double)best->sum / (double)best->cnt), (unsigned long long)g_events,
               (double)best->sum / (double)best->cnt / 1e6, (unsigned long long)p95,
               (unsigned long long)best->key);
        fflush(stdout);
        g_events = 0;
        for (int i = 0; i < 128; i++) {
            g_tf_slots[i].sum = g_tf_slots[i].cnt = 0;
            memset(g_tf_slots[i].hist, 0, sizeof g_tf_slots[i].hist);
        }
        return;
    }
    uint64_t perf = perf_total();
    if (!g_cnt) {
        printf("fps=-- ev=%llu perf=%llu (no frame deltas)\n",
               (unsigned long long)g_events, (unsigned long long)perf);
        fflush(stdout);
        return;
    }
    uint64_t acc = 0, p95 = 0;
    for (int i = 0; i < 256; i++) {
        acc += g_hist[i];
        if (!p95 && acc * 100 >= g_cnt * 95) p95 = (uint64_t)i;
    }
    printf("fps=%.1f ev=%llu perf=%llu avg=%.2fms p95=%llums\n",
           1e9 / ((double)g_sum / (double)g_cnt), (unsigned long long)g_events,
           (unsigned long long)perf,
           (double)g_sum / (double)g_cnt / 1e6, (unsigned long long)p95);
    fflush(stdout);
    g_sum = g_cnt = 0;
    g_events = 0;
    memset(g_hist, 0, sizeof g_hist);
}


/* ---------- tracefs uprobe backend (universal fallback) ---------- */

static int write_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, text, strlen(text));
    close(fd);
    return n == (ssize_t)strlen(text) ? 0 : -1;
}

static const char *tracefs_root(void)
{
    if (access("/sys/kernel/tracing/uprobe_events", F_OK) == 0) return "/sys/kernel/tracing";
    if (access("/sys/kernel/debug/tracing/uprobe_events", F_OK) == 0) return "/sys/kernel/debug/tracing";
    return NULL;
}

static int tracefs_start(struct tracefs_state *t, pid_t pid, const char *path, uint64_t off)
{
    memset(t, 0, sizeof *t);
    const char *root = tracefs_root();
    if (!root) return -1;
    snprintf(t->root, sizeof t->root, "%s", root);
    snprintf(t->name, sizeof t->name, "ktufps_%d", (int)pid);
    t->fd = -1;

    char events[300], def[512];
    snprintf(events, sizeof events, "%s/uprobe_events", t->root);
    snprintf(def, sizeof def, "-:uprobes/%s\n", t->name);
    write_file(events, def);
    snprintf(def, sizeof def, "p:uprobes/%s %s:0x%llx\n", t->name, path, (unsigned long long)off);
    if (write_file(events, def) != 0) return -1;

    snprintf(t->inst_dir, sizeof t->inst_dir, "%s/instances/%s", t->root, t->name);
    mkdir(t->inst_dir, 0755);
    char p[400];
    snprintf(p, sizeof p, "%s/tracing_on", t->inst_dir);
    write_file(p, "1\n");
    snprintf(t->enable_path, sizeof t->enable_path,
             "%s/events/uprobes/%s/enable", t->inst_dir, t->name);
    if (write_file(t->enable_path, "1\n") != 0) return -1;
    snprintf(t->pipe_path, sizeof t->pipe_path, "%s/trace_pipe", t->inst_dir);
    t->fd = open(t->pipe_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    return t->fd >= 0 ? 0 : -1;
}

static void tracefs_stop(struct tracefs_state *t)
{
    if (!t->root[0]) return;
    if (t->fd >= 0) close(t->fd);
    if (t->enable_path[0]) write_file(t->enable_path, "0\n");
    if (t->inst_dir[0]) rmdir(t->inst_dir);
    char events[300], def[128];
    snprintf(events, sizeof events, "%s/uprobe_events", t->root);
    snprintf(def, sizeof def, "-:uprobes/%s\n", t->name);
    write_file(events, def);
}

static void tracefs_consume(struct tracefs_state *t, int *events)
{
    if (t->fd < 0) return;
    for (;;) {
        ssize_t n = read(t->fd, t->buf + t->used, sizeof t->buf - t->used - 1);
        if (n <= 0) break;
        t->used += (size_t)n;
        if (t->used >= sizeof t->buf - 1) t->used = 0;
    }
    size_t start = 0;
    for (size_t i = 0; i < t->used; i++) {
        if (t->buf[i] != '\n') continue;
        t->buf[i] = 0;
        char *line = t->buf + start;
        start = i + 1;
        char marker[96];
        snprintf(marker, sizeof marker, ": %s:", t->name);
        char *m = strstr(line, marker);
        if (!m) continue;
        /* timestamp ends at the ':' in marker; scan back to the field start */
        char *p = m;
        while (p > line && p[-1] != ' ') p--;
        uint64_t ts = (uint64_t)(strtod(p, NULL) * 1e9);
        /* group by tid: task field is the first space-delimited token */
        char *task = line;
        while (*task == ' ') task++;
        char *sp = strchr(task, ' ');
        long tid = 0;
        if (sp) {
            *sp = 0;
            char *dash = strrchr(task, '-');
            if (dash) tid = atol(dash + 1);
        }
        struct tf_slot *slot = NULL;
        for (int i = 0; i < 128; i++)
            if (g_tf_slots[i].key == (uint64_t)tid) { slot = &g_tf_slots[i]; break; }
        if (!slot) for (int i = 0; i < 128; i++)
            if (!g_tf_slots[i].key) { slot = &g_tf_slots[i]; slot->key = (uint64_t)tid; break; }
        if (slot) {
            if (slot->last && ts > slot->last) {
                uint64_t d = ts - slot->last;
                if (d > 1000000ULL && d < 200000000ULL) {
                    uint64_t ms = d / 1000000ULL;
                    if (ms < 256) slot->hist[ms]++;
                    slot->sum += d;
                    slot->cnt++;
                }
            }
            slot->last = ts;
        }
        t->last_ts = ts;
        (*events)++;
    }
    if (start) {
        memmove(t->buf, t->buf + start, t->used - start);
        t->used -= start;
    }
}

/* ---------- main ---------- */

static int attach_pid(pid_t pid, const char *path, uint64_t off, int prog_fd, int *fds, int max)
{
    char dir[64];
    snprintf(dir, sizeof dir, "/proc/%d/task", (int)pid);
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *de;
    int n = 0;
    while ((de = readdir(d)) && n < max) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t tid = (pid_t)atoi(de->d_name);
        int fd = attach_one(tid, path, off, prog_fd);
        if (fd >= 0) fds[n++] = fd;
    }
    closedir(d);
    return n;
}

int main(int argc, char **argv)
{
    struct sym_cand cand[MAX_SYM];
    int n = find_candidates(LIBGUI64, cand, MAX_SYM);
    if (n <= 0) {
        fprintf(stderr, "没有在 %s 找到 queueBuffer 符号\n", LIBGUI64);
        return 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "--symbols")) {
        for (int i = 0; i < n; i++)
            printf("%3d 0x%08llx %s\n", cand[i].score,
                   (unsigned long long)cand[i].off, cand[i].name);
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr, "用法: %s <pid> [秒] | --symbols\n", argv[0]);
        return 2;
    }
    pid_t pid = (pid_t)atoi(argv[1]);
    int secs = 0, force_tf = 1;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--tracefs")) force_tf = 1;
        else if (!strcmp(argv[i], "--ebpf")) force_tf = 0;
        else if (!secs) secs = atoi(argv[i]);
    }
    if (pid <= 0) { fprintf(stderr, "无效 pid\n"); return 2; }

    struct rlimit rl = { RLIM_INFINITY, RLIM_INFINITY };
    setrlimit(RLIMIT_MEMLOCK, &rl);

    printf("symbol score=%d off=0x%llx %s\n", cand[0].score,
           (unsigned long long)cand[0].off, cand[0].name);
    struct ring rb;
    memset(&rb, 0, sizeof rb);
    if (!force_tf) {
        int map_fd = bpf_create_ringbuf(RING_BYTES);
        if (map_fd < 0) { perror("BPF_MAP_CREATE"); force_tf = 1; }
        else {
            int prog_fd = bpf_load_prog(map_fd);
            if (prog_fd < 0) { perror("BPF_PROG_LOAD"); force_tf = 1; }
            else if (ring_open(&rb, map_fd, RING_BYTES) != 0) { perror("ring mmap"); force_tf = 1; }
            else {
                g_nfd = attach_pid(pid, LIBGUI64, cand[0].off, prog_fd, g_fds, MAX_FD);
                if (g_nfd <= 0) force_tf = 1;
            }
        }
    }
    if (force_tf) {
        if (tracefs_start(&g_tf, pid, LIBGUI64, cand[0].off) != 0) {
            fprintf(stderr, "eBPF 与 tracefs 均不可用\n"); return 1;
        }
        g_tf_on = 1;
        printf("attached pid=%d backend=tracefs\n", (int)pid);
    } else {
        printf("attached pid=%d threads=%d backend=ebpf\n", (int)pid, g_nfd);
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    uint64_t t0 = now_ns(), last = t0;
    while (!g_stop) {
        if (g_tf_on) {
            int nev = 0;
            tracefs_consume(&g_tf, &nev);
            g_events += (uint64_t)nev;
        } else {
            ring_consume(&rb);
        }
        uint64_t t = now_ns();
        if (!g_tf_on && !g_tf_tried && t - t0 > 2000000000ULL && g_events == 0) {
            g_tf_tried = 1;
            if (tracefs_start(&g_tf, pid, LIBGUI64, cand[0].off) == 0) {
                g_tf_on = 1;
                printf("eBPF 未收到事件，切换 backend=tracefs\n");
            }
        }
        if (t - last >= 1000000000ULL) {
            print_stats();
            last = t;
            if (secs > 0 && (t - t0) / 1000000000ULL >= (uint64_t)secs) break;
        }
        usleep(100000);
    }
    for (int i = 0; i < g_nfd; i++) close(g_fds[i]);
    if (g_tf_on) tracefs_stop(&g_tf);
    return 0;
}
