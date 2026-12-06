/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <elf.h>
#include <inttypes.h>
#include <sys/wait.h>

/* Reader/parser seams: test the exact kernel layout without root or tracefs. */
#include "../tools/fps_trace.c"
#include "../tools/fps_bpf.c"
#include "../tools/fps_sample.h"

struct collected { unsigned n; pid_t tid; uint64_t ns; };
static void record(void *ctx, pid_t tid, uint64_t ns)
{
    struct collected *c = ctx;
    c->n++;
    c->tid = tid;
    c->ns = ns;
}

static void test_trace(void)
{
    int procfd = fps_proc_open(getpid()), p[2];
    assert(procfd >= 0 && !pipe2(p, O_NONBLOCK | O_CLOEXEC));
    struct fps_trace t = {.procfd = procfd, .fd = p[0], .name = "ktufps_test"};
    struct collected data = {0};
    char text[1024];
    int n = snprintf(text, sizeof text,
        " frame-producer 1-%d [007] DNZff 101.234567: ktufps_test: (0x1234)\n"
        " unrelated-2147483647 [002] ..... 102.000000: ktufps_test: (0x1234)\n"
        " wrong-probe-%d [003] ..... 102.000000: ktufps_test_2: (0x1234)\n",
        (int)getpid(), (int)getpid());
    assert(n > 20 && write(p[1], text, 20) == 20);
    assert(!fps_trace_drain(&t, record, &data) && data.n == 0);
    assert(write(p[1], text + 20, (size_t)n - 20) == n - 20);
    assert(!fps_trace_drain(&t, record, &data) && data.n == 1);
    assert(data.tid == getpid() && data.ns == UINT64_C(101234567000));
    char oversized[2048];
    memset(oversized, 'x', sizeof oversized);
    oversized[sizeof oversized - 1] = '\n';
    assert(write(p[1], oversized, sizeof oversized) == (ssize_t)sizeof oversized);
    n = snprintf(text, sizeof text,
        " frame [%d] draw-%d [032] 1.123456789: ktufps_test: (0x1234)\n"
        " bad-time-%d [000] .. 1.: ktufps_test: test\n",
        1, (int)getpid(), (int)getpid());
    assert(write(p[1], text, (size_t)n) == n);
    assert(!fps_trace_drain(&t, record, &data) && data.n == 2);
    assert(data.ns == UINT64_C(1123456789));
    close(procfd); close(p[0]); close(p[1]);
    puts("PASS trace: split/long lines, thread names, exact event, foreign TID");
}

static void header(unsigned char *data, size_t i, uint32_t len)
{
    memcpy(data + i, &len, sizeof len);
}
static void payload(unsigned char *data, size_t i, uint32_t pid, uint32_t tid)
{
    struct sample e = {.ns = 123456789, .pid_tid = (uint64_t)pid << 32 | tid};
    memcpy(data + i + RECORD_HEADER, &e, sizeof e);
}

static void test_ring(void)
{
    _Alignas(8) unsigned char storage[256] = {0};
    uint64_t cons = 0, prod = 24 * 4;
    struct fps_bpf b = {.pid = 42, .size = 128, .data = storage, .consumer = &cons, .producer = &prod};
    struct collected r = {0};
    header(storage, 0, sizeof(struct sample)); payload(storage, 0, 42, 44);
    header(storage, 24, sizeof(struct sample) | RING_DISCARD); payload(storage, 24, 42, 45);
    header(storage, 48, sizeof(struct sample) | RING_BUSY); payload(storage, 48, 42, 46);
    header(storage, 72, sizeof(struct sample)); payload(storage, 72, 99, 47);
    assert(!fps_bpf_drain(&b, record, &r) && cons == 48 && r.n == 1 && r.tid == 44);
    header(storage, 48, sizeof(struct sample));
    assert(!fps_bpf_drain(&b, record, &r) && cons == prod && r.n == 2 && r.tid == 46);
    cons = 120; prod = 144;
    header(storage, 120, sizeof(struct sample)); payload(storage, 120, 42, 48);
    assert(!fps_bpf_drain(&b, record, &r) && cons == prod && r.n == 3 && r.tid == 48);
    cons = 0; prod = 8; header(storage, 0, 4096);
    assert(fps_bpf_drain(&b, record, &r) < 0 && errno == EPROTO && cons == 0);
    cons = 0; prod = 16; header(storage, 0, 3); /* header + payload padded to 8 bytes */
    assert(!fps_bpf_drain(&b, record, &r) && cons == prod && r.n == 3);
    puts("PASS ring: ABI length, BUSY, DISCARD, wrap, foreign TGID, corrupt length");
}

static void test_stats(void)
{
    struct fps_stats *s = fps_stats_new();
    assert(s);
    struct fps_result r;
    for (unsigned int i = 0; i < 10; ++i) {
        fps_stats_event(s, 42, 1000000000U + i * UINT64_C(16666667));
        if (i < 4) fps_stats_event(s, 43, 1000000000U + i * UINT64_C(8333333));
    }
    fps_stats_event(s, 42, 1000000000U); /* out of order */
    fps_stats_event(s, 42, 6000000000U); /* idle gap */
    fps_stats_window(s, &r);
    assert(r.tid == 42 && r.samples == 9 && r.events == 16);
    assert(r.fps > 59.9 && r.fps < 60.1 && r.avg_us == 16667 && r.p95_us == 17000);
    fps_stats_window(s, &r);
    assert(!r.tid && !r.samples && !r.events && !r.fps);
    fps_stats_free(s);
    puts("PASS stats: expected 60 Hz, isolate producer thread, no stale samples");
}

static void expect_file(const char *path, const char *x, const char *y)
{
    char buf[640];
    FILE *f = fopen(path, "r");
    assert(f);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f); buf[n] = 0;
    assert(strstr(buf, x) && strstr(buf, y));
}
static void test_status(void)
{
    char dir[] = "/tmp/ktu-fps-status.XXXXXX", path[256], lock[256];
    assert(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/fps", dir);
    snprintf(lock, sizeof lock, "%s/.fps.lock", dir);
    struct fps_status s, other;
    assert(!fps_status_open(&s, path));
    assert(fps_status_open(&other, path) < 0 && (errno == EWOULDBLOCK || errno == EAGAIN));
    struct fps_result r = {.tid = 44, .samples = 9, .events = 10,
                           .fps = 60.0, .avg_us = 16667, .p95_us = 17000};
    assert(!fps_status_write(&s, 42, "tracefs", "ok", &r));
    expect_file(path, "state=ok\n", "pid=42\ntid=44\n");
    expect_file(path, "fps=60.0\n", "updated_boottime_ms=");
    assert(!fps_status_write(&s, 42, "tracefs", "no_data", &r));
    expect_file(path, "state=no_data\n", "samples=0\nfps=\n");
    fps_status_close(&s);
    assert(!fps_status_open(&other, path));
    fps_status_close(&other);
    assert(!unlink(path) && !unlink(lock) && !rmdir(dir));
    puts("PASS state: single writer, valid sample and no-data clear");
}

static void test_symbols(void)
{
    char path[] = "/tmp/ktu-fps-elf.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    Elf64_Ehdr e = {0};
    memcpy(e.e_ident, ELFMAG, SELFMAG);
    e.e_ident[EI_CLASS] = ELFCLASS64;
    e.e_ident[EI_DATA] = ELFDATA2LSB;
    e.e_ident[EI_VERSION] = EV_CURRENT;
    e.e_machine = EM_AARCH64;
    e.e_type = ET_DYN;
    e.e_version = EV_CURRENT;
    e.e_ehsize = sizeof e;
    e.e_phoff = sizeof e;
    e.e_phentsize = sizeof(Elf64_Phdr);
    e.e_phnum = 1;
    e.e_shoff = 0x300;
    e.e_shentsize = sizeof(Elf64_Shdr);
    e.e_shnum = 4;
    Elf64_Phdr p = {.p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_vaddr = 0x2000,
                    .p_offset = 0x100, .p_filesz = 0x100, .p_memsz = 0x200};
    static const char *names[] = {
        "_ZN7android7Surface11queueBufferEP19ANativeWindowBufferi",
        "_ZN7android7Surface19queueBufferInternalEP13ANativeWindowP19ANativeWindowBufferi",
        "_ZN7android7Surface16queueBufferBeginEv",
        "_ZN7android7Surface27getDequeueBufferInputLockedE",
        "_ZN7android7Surface12queueBuffersEv",
        "_ZN7android7Surface16hook_queueBufferEP13ANativeWindowP19ANativeWindowBufferi",
    };
    static const Elf64_Addr addr[] = {0x2040, 0x2040, 0x2048, 0x2050, 0x2054, 0x2158};
    Elf64_Sym syms[8] = {0};
    char str[512] = {0};
    size_t cursor = 1;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        syms[i + 1] = (Elf64_Sym){.st_name = (Elf64_Word)cursor, .st_value = addr[i],
                                 .st_shndx = 3, .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_FUNC)};
        strcpy(str + cursor, names[i]);
        cursor += strlen(names[i]) + 1;
    }
    syms[7] = syms[6]; syms[7].st_shndx = SHN_UNDEF; syms[7].st_value = 0x2070;
    Elf64_Shdr sections[4] = {0};
    sections[1] = (Elf64_Shdr){.sh_type = SHT_DYNSYM, .sh_link = 2, .sh_offset = 0x500,
                              .sh_size = sizeof syms, .sh_entsize = sizeof syms[0]};
    sections[2] = (Elf64_Shdr){.sh_type = SHT_STRTAB, .sh_offset = 0x600, .sh_size = cursor};
    sections[3] = (Elf64_Shdr){.sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                              .sh_addr = 0x2000, .sh_offset = 0x100, .sh_size = 0x100};
    assert(pwrite(fd, &e, sizeof e, 0) == (ssize_t)sizeof e);
    assert(pwrite(fd, &p, sizeof p, (off_t)e.e_phoff) == (ssize_t)sizeof p);
    assert(pwrite(fd, sections, sizeof sections, (off_t)e.e_shoff) == (ssize_t)sizeof sections);
    assert(pwrite(fd, syms, sizeof syms, 0x500) == (ssize_t)sizeof syms);
    assert(pwrite(fd, str, cursor, 0x600) == (ssize_t)cursor);
    struct fps_symbol a[FPS_MAX_SYM];
    assert(fps_symbols(path, a, FPS_MAX_SYM) == 1 && a[0].off == 0x140 && a[0].score == 100);
    e.e_machine = EM_X86_64;
    assert(pwrite(fd, &e, sizeof e, 0) == (ssize_t)sizeof e);
    assert(fps_symbols(path, a, FPS_MAX_SYM) == -1 && errno == ENOTSUP);
    e.e_machine = EM_AARCH64;
    e.e_phoff = UINT64_MAX - 10;
    assert(pwrite(fd, &e, sizeof e, 0) == (ssize_t)sizeof e);
    assert(fps_symbols(path, a, FPS_MAX_SYM) == -1 && errno == ENOEXEC);
    close(fd); unlink(path);
    puts("PASS ELF: executable offset, dedup, reject noise/undefined/BSS/wrong arch");
}

int main(void)
{
    test_trace();
    test_ring();
    test_stats();
    test_status();
    test_symbols();
    return 0;
}
