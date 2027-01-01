/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "../src/gpu_cap.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Build gpu_cap.c and this file with -DKTU_GPU_SYSFS_ROOT='"/tmp/<unique>/sys"'
 * and -Wl,--wrap=write,--wrap=open. Only the synthetic max values are emulated. */
#ifndef KTU_GPU_SYSFS_ROOT
#error Compile tests with a unique synthetic KTU_GPU_SYSFS_ROOT
#endif
#define SYS KTU_GPU_SYSFS_ROOT
#define DEV SYS "/class/devfreq"
#define GPU DEV "/3d00000.gpu"
#define BUS DEV "/gpu-ddr"
#define KGSL SYS "/class/kgsl/kgsl-3d0"
#define MAX GPU "/max_freq"
#define MIN GPU "/min_freq"
#define LEDGER SYS "/powerd.gpu-ledger"
#define BOOT "56de1ef7-b278-48fc-a9c2-5a988382794e"
#define BOOT2 "56de1ef7-b278-48fc-a9c2-5a988382794f"

static enum { SYNC, DEFER, OVERRIDE, REJECT, REJECT_MATCH } behavior;
static const char *node_path = MAX;
static char request[64];
static size_t request_len;
static unsigned int writes;
static int break_read, external_on_write_open, busy_on_write_open;

int __real_open(const char *path, int flags, ...);
ssize_t __real_write(int fd, const void *buf, size_t count);

static void put(const char *path, const char *s)
{
    int fd = __real_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(__real_write(fd, s, strlen(s)) == (ssize_t)strlen(s));
    assert(close(fd) == 0);
}

int __wrap_open(const char *path, int flags, ...)
{
    if (strcmp(path, node_path) == 0) {
        if ((flags & O_ACCMODE) == O_RDONLY && break_read) {
            errno = EIO;
            return -1;
        }
        if ((flags & O_ACCMODE) == O_WRONLY) {
            if (busy_on_write_open) { errno = EACCES; return -1; }
            if (external_on_write_open) {
                put(node_path, "700000000\n");
                external_on_write_open = 0;
            }
        }
    }
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        int mode = va_arg(args, int);
        va_end(args);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}

ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    struct stat sent, live;
    if (fstat(fd, &sent) != 0 || stat(node_path, &live) != 0 ||
        sent.st_dev != live.st_dev || sent.st_ino != live.st_ino)
        return __real_write(fd, data, size);
    assert(access(LEDGER, F_OK) == 0); /* persisted intent precedes the only write */
    writes++;
    switch (behavior) {
    case DEFER:
        assert(size < sizeof request && !request_len);
        memcpy(request, data, size);
        request[size] = '\0';
        request_len = size;
        return (ssize_t)size;
    case OVERRIDE:
        put(node_path, "600000000\n");
        return (ssize_t)size;
    case REJECT_MATCH:
        put(node_path, "2\n");
        errno = EBUSY;
        return -1;
    case REJECT:
        errno = EBUSY;
        return -1;
    default:
        assert(ftruncate(fd, 0) == 0); /* sysfs store replaces the value, not bytes */
        return __real_write(fd, data, size);
    }
}

static void settle(void)
{
    assert(request_len > 0);
    put(node_path, request);
    request_len = 0;
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    (void)st; (void)type; (void)ftw;
    return remove(path);
}

static void reset(void)
{
    if (access(SYS, F_OK) == 0) assert(nftw(SYS, remove_one, 12, FTW_DEPTH | FTW_PHYS) == 0);
    assert(mkdir(SYS, 0700) == 0);
    assert(mkdir(SYS "/class", 0700) == 0);
    assert(mkdir(DEV, 0700) == 0);
    assert(mkdir(SYS "/class/kgsl", 0700) == 0);
    behavior = SYNC;
    node_path = MAX;
    writes = request_len = 0;
    break_read = external_on_write_open = busy_on_write_open = 0;
}

static void devfreq(const char *dir)
{
    char path[GPU_CAP_PATH_SIZE];
    assert(mkdir(dir, 0700) == 0);
    snprintf(path, sizeof path, "%s/available_frequencies", dir);
    put(path, "800000000\t500000000 900000000 300000000 500000000 700000000\n");
    snprintf(path, sizeof path, "%s/min_freq", dir);
    put(path, "300000000\n");
    snprintf(path, sizeof path, "%s/max_freq", dir);
    put(path, "900000000\n");
    snprintf(path, sizeof path, "%s/cur_freq", dir);
    put(path, "700000000\n");
}

static void kgsl(void)
{
    assert(mkdir(KGSL, 0700) == 0);
    put(KGSL "/gpu_available_frequencies", "820000000 659000000 400000000 300000000\n");
    put(KGSL "/num_pwrlevels", "4\n");
    put(KGSL "/min_pwrlevel", "3\n");
    put(KGSL "/max_pwrlevel", "0\n");
    put(KGSL "/thermal_pwrlevel", "0\n");
    put(KGSL "/max_gpuclk", "820000000\n");
    put(KGSL "/gpuclk", "659000000\n");
}

static void status(const struct gpu_cap *gpu, const char *state, unsigned long max)
{
    struct gpu_cap_reading r = gpu_cap_read(gpu);
    if (strcmp(r.state, state) || r.cap_hz != max)
        fprintf(stderr, "expected %s/%lu, got %s/%lu\n", state, max, r.state, r.cap_hz);
    assert(strcmp(r.state, state) == 0 && r.cap_hz == max);
}

static void init(struct gpu_cap *gpu)
{
    assert(gpu_cap_probe(gpu) == 0);
    assert(gpu_cap_init(gpu, LEDGER, BOOT) == 0);
}

static void test_probe(void)
{
    struct gpu_cap gpu;
    reset();
    devfreq(BUS);
    assert(gpu_cap_probe(&gpu) == -1 && strcmp(gpu.backend, "none") == 0);
    status(&gpu, "unsupported", 0);
    kgsl();
    assert(gpu_cap_probe(&gpu) == 0 && strcmp(gpu.backend, "kgsl") == 0);
    devfreq(GPU);
    put(MAX, "850000000\n");
    assert(gpu_cap_probe(&gpu) == 0 && strcmp(gpu.backend, "devfreq") == 0);
    assert(gpu.max_hz == 850000000UL && gpu.frequency_count == 5);
    assert(gpu.frequencies_hz[0] == 300000000UL && gpu.frequencies_hz[4] == 900000000UL);
    assert(gpu_cap_read(&gpu).current_hz == 700000000UL);
    assert(chmod(MAX, 0400) == 0);
    assert(gpu_cap_probe(&gpu) == 0 && strcmp(gpu.backend, "kgsl") == 0);
    assert(chmod(MAX, 0600) == 0);
    assert(unlink(MIN) == 0);
    assert(gpu_cap_probe(&gpu) == 0 && strcmp(gpu.backend, "kgsl") == 0);
    put(MIN, "300000000\n");
    put(GPU "/available_frequencies", "300000000 0 not-a-number 900000000\n");
    assert(gpu_cap_probe(&gpu) == 0 && strcmp(gpu.backend, "kgsl") == 0);
    assert(writes == 0 && access(LEDGER, F_OK) != 0);

    reset();
    devfreq(DEV "/devfreq0");
    put(DEV "/devfreq0/name", "mali-gpu-memlat\n");
    assert(gpu_cap_probe(&gpu) == -1);
    put(DEV "/devfreq0/name", "mali\n");
    assert(gpu_cap_probe(&gpu) == 0);
    assert(unlink(DEV "/devfreq0/cur_freq") == 0);
    assert(gpu_cap_probe(&gpu) == 0 && gpu_cap_read(&gpu).current_hz == 0);
}

static void test_caps(void)
{
    struct gpu_cap gpu;
    reset();
    devfreq(GPU);
    put(MAX, "850000000\n");
    put(GPU "/governor", "identity\n");
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 0, "a") == -1 && !writes);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 1); /* floor(630 MHz) = 500 MHz */
    status(&gpu, "active", 500000000);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 0 && writes == 1);
    assert(gpu_cap_update(&gpu, 1, 78, "b") == 1); /* floor(702 MHz) = 700 MHz */
    status(&gpu, "active", 700000000);
    assert(gpu_cap_update(&gpu, 1, 100, "c") == 1);
    status(&gpu, "idle", 850000000); /* restore exact baseline, not table maximum */
    assert(access(LEDGER, F_OK) != 0);
    put(MAX, "400000000\n");
    assert(gpu_cap_update(&gpu, 1, 70, "d") == 0 && writes == 3);
    status(&gpu, "idle", 400000000);
    assert(gpu_cap_update(&gpu, 1, 100, "e") == 0 && writes == 3);
    assert(gpu_cap_update(&gpu, 1, 45, "f") == 0);
    status(&gpu, "floor", 400000000);
    assert(gpu_cap_update(&gpu, 0, 0, "g") == 0);
    status(&gpu, "disabled", 400000000);
    char text[32];
    int fd = __real_open(GPU "/governor", O_RDONLY);
    assert(fd >= 0 && read(fd, text, sizeof text) == 9 && !memcmp(text, "identity\n", 9));
    assert(close(fd) == 0);
    assert(gpu_cap_read(&gpu).current_hz == 700000000);
}

static void test_kgsl_boost(void)
{
    struct gpu_cap gpu;
    reset();
    kgsl();
    put(KGSL "/gpu_available_frequencies", "1200000000 659000000 422000000 300000000\n");
    put(KGSL "/max_gpuclk", "1200000000\n");
    node_path = KGSL "/max_pwrlevel";
    put(KGSL "/min_pwrlevel", "1\n");
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 0 && writes == 0);
    status(&gpu, "floor", 1200000000);
    put(KGSL "/min_pwrlevel", "2\n");
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 0 && writes == 0);
    status(&gpu, "floor", 1200000000); /* equality cannot create a claim */
    assert(access(LEDGER, F_OK) != 0);

    put(KGSL "/min_pwrlevel", "3\n");
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 1);
    status(&gpu, "active", 422000000);

    /* KGSL clamps a boosted sysfs minimum to the already configured max. */
    put(KGSL "/min_pwrlevel", "2\n");
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 0 && writes == 1);
    status(&gpu, "active", 422000000);
    assert(access(LEDGER, F_OK) == 0);
    init(&gpu); /* ownership must survive a restart while the floor is high */
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 0 && writes == 1);
    status(&gpu, "active", 422000000);
    put(KGSL "/min_pwrlevel", "3\n");
    assert(gpu_cap_update(&gpu, 1, 38, "normal") == 0 && writes == 1);
    status(&gpu, "active", 422000000);

    put(KGSL "/min_pwrlevel", "2\n");
    assert(gpu_cap_update(&gpu, 0, 38, "off") == 1 && writes == 2);
    status(&gpu, "disabled", 1200000000);
    assert(access(LEDGER, F_OK) != 0);
}

static void test_kgsl_floor_edges(void)
{
    struct gpu_cap gpu;
    reset();
    kgsl();
    node_path = KGSL "/max_pwrlevel";
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 82, "loose") == 1);
    put(KGSL "/min_pwrlevel", "2\n");
    assert(gpu_cap_update(&gpu, 1, 50, "tight") == 0 && writes == 1);
    status(&gpu, "pending", 659000000); /* keep old cap; new target is the floor */
    put(KGSL "/min_pwrlevel", "3\n");
    assert(gpu_cap_update(&gpu, 1, 50, "tight") == 1 && writes == 2);
    status(&gpu, "active", 400000000);

    /* Simulate a vendor floor temporarily above the stored max. A restore
     * exactly at that floor is not clamped away and releases the claim. */
    put(KGSL "/min_pwrlevel", "0\n");
    assert(gpu_cap_update(&gpu, 1, 50, "tight") == 0 && writes == 2);
    status(&gpu, "pending", 400000000);
    assert(gpu_cap_update(&gpu, 1, 100, "full") == 1 && writes == 3);
    status(&gpu, "idle", 820000000);
    assert(access(LEDGER, F_OK) != 0);
}

#define GMU KGSL "/gmu/dcvs/aggregated_max_gpuclk"
static void test_gmu_floor(void)
{
    struct gpu_cap gpu;
    reset(); kgsl(); node_path = KGSL "/max_pwrlevel";
    put(KGSL "/gpu_available_frequencies", "1200000000 422000000 382000000 160000000\n");
    put(KGSL "/gpuclk", "160000000\n");
    assert(!mkdir(KGSL "/gmu",0700) && !mkdir(KGSL "/gmu/dcvs",0700));
    init(&gpu);
    assert(gpu_cap_pct_opp(&gpu,38)==422000000 && gpu_cap_pct_opp(&gpu,35)==382000000);
    assert(gpu_cap_pct_opp(&gpu,32)==382000000 && !gpu_cap_pct_opp(&gpu,-1));
    put(GMU,"1200000000\n");
    assert(gpu_cap_update(&gpu,1,38,"a")==1);
    status(&gpu,"pending",1200000000);
    assert(!strcmp(gpu_cap_read(&gpu).reason,"gmu_settling"));
    put(GMU,"422000000\n");status(&gpu,"active",422000000);
    put(KGSL "/min_pwrlevel","1\n");
    assert(!gpu_cap_update(&gpu,1,35,"a") && writes==1);
    assert(!strcmp(gpu_cap_read(&gpu).reason,"floor_above"));
    put(KGSL "/min_pwrlevel","2\n");
    put(GMU,"12345\n");
    assert(!gpu_cap_update(&gpu,1,35,"a") && writes==1);
    status(&gpu,"pending",422000000); /* unknown OPP is not evidence */
    put(GMU,"422000000\n");
    assert(gpu_cap_update(&gpu,1,35,"a")==1 && writes==2);
    status(&gpu,"pending",422000000);
    put(GMU,"382000000\n");
    assert(!gpu_cap_update(&gpu,1,35,"a") && writes==2);
    status(&gpu,"active",382000000);
    struct gpu_cap_reading r=gpu_cap_read(&gpu);
    assert(r.min_hz==382000000 && r.node_hz==382000000 && r.thermal_hz==1200000000);
    put(KGSL "/gpuclk","422000000\n");
    assert(!strcmp(gpu_cap_read(&gpu).reason,"clock_above"));
    put(KGSL "/gpuclk","160000000\n");
    put(GMU,"160000000\n");status(&gpu,"active",160000000);
    assert(gpu_cap_read(&gpu).node_hz==382000000 && writes==2);
    put(GMU,"bad\n");status(&gpu,"active",382000000);
    put(GMU,"382000000\n");
    put(KGSL "/min_pwrlevel","3\n");
    assert(!gpu_cap_update_hz(&gpu,1,160000000,"a") && writes==2);
    behavior=REJECT;
    assert(gpu_cap_update(&gpu,1,38,"a")==-1);
    assert(gpu_cap_read(&gpu).io_error==EBUSY && !strcmp(gpu_cap_read(&gpu).reason,"write_max"));
    behavior=SYNC;
    assert(gpu_cap_update(&gpu,0,0,"off")==1);
    assert(gpu_cap_read(&gpu).node_hz==1200000000 && access(LEDGER,F_OK)!=0);
    puts("PASS GPU firmware: lag, invalid, tighter, floor above/equal, clock, errno, release");
    /* A failed store is not our claim, even if another writer hits the target. */
    behavior=REJECT_MATCH;
    assert(gpu_cap_update(&gpu,1,35,"new")==-1 && !gpu.owned_hz);
    assert(!strcmp(gpu_cap_read(&gpu).reason,"write_unconfirmed"));
    unsigned before=writes;
    assert(!gpu_cap_update(&gpu,0,0,"off") && writes==before);
    assert(gpu_cap_read(&gpu).node_hz==382000000);
    /* Crash after intent sync but before confirmed store. Don't restore up. */
    behavior=SYNC;
    put(node_path,"0\n");
    assert(gpu_cap_update(&gpu,1,38,"before")==1);
    FILE *f=fopen(LEDGER,"r"); assert(f);
    char header[256], path[GPU_CAP_PATH_SIZE*2];
    assert(fgets(header,sizeof header,f) && fgets(path,sizeof path,f)); fclose(f);
    f=fopen(LEDGER,"w");assert(f);
    assert(fprintf(f,"%s%s2 1200000000 422000000 382000000\n61\n",header,path)>0);
    assert(!fclose(f)); init(&gpu);before=writes;
    assert(!gpu_cap_update(&gpu,0,0,"stop") && writes==before);
    assert(gpu_cap_read(&gpu).node_hz==422000000 && !gpu.owned_hz);
    puts("PASS GPU ownership: interrupted KGSL intent, failed write with matching third-party cap");
}

#define VISIBLE KGSL "/max_gpuclk"
#define SYS_MAX SYS "/kernel/gpu/gpu_max_clock"
static void alias_clock(const char *mhz, const char *level)
{
    put(KGSL "/max_clock_mhz", mhz);
    put(SYS_MAX, mhz);
    put(KGSL "/thermal_pwrlevel", level);
}

static void test_visible_boost(void)
{
    struct gpu_cap gpu;
    reset(); kgsl(); node_path = VISIBLE;
    put(KGSL "/gpu_available_frequencies", "1200000000 422000000 382000000 160000000\n");
    put(VISIBLE, "1200000000\n"); put(KGSL "/gpuclk", "160000000\n");
    assert(!mkdir(KGSL "/gmu",0700) && !mkdir(KGSL "/gmu/dcvs",0700));
    assert(!mkdir(SYS "/kernel",0700) && !mkdir(SYS "/kernel/gpu",0700));
    init(&gpu);
    assert(!gpu_cap_select_visible(&gpu)); /* missing GMU/aliases */
    put(GMU, "1200000000\n"); alias_clock("1200\n","0\n");
    put(SYS_MAX, "422\n"); assert(!gpu_cap_select_visible(&gpu));
    put(SYS_MAX, "1200\n"); assert(gpu_cap_select_visible(&gpu)==1);
    assert(gpu_cap_update(&gpu,1,38,"a")==1 && writes==1);
    alias_clock("422\n","1\n"); put(GMU,"422000000\n");
    status(&gpu,"active",422000000);
    /* Reproduce the observed conflict. Boost requests 422, scene asks 382. */
    put(KGSL "/min_pwrlevel","1\n");put(KGSL "/gpuclk","422000000\n");
    assert(gpu_cap_update(&gpu,1,32,"a")==1 && writes==2);
    alias_clock("382\n","2\n");
    assert(!strcmp(gpu_cap_read(&gpu).reason,"gmu_settling"));
    put(GMU,"382000000\n");assert(!strcmp(gpu_cap_read(&gpu).reason,"clock_above"));
    put(KGSL "/gpuclk","382000000\n");status(&gpu,"active",382000000);
    struct gpu_cap_reading r=gpu_cap_read(&gpu);
    assert(r.min_hz==422000000 && r.node_hz==382000000 && r.peer_hz==1200000000);
    assert(!gpu_cap_update(&gpu,1,35,"a") && writes==2);
    init(&gpu);assert(gpu_cap_select_visible(&gpu)==1 && gpu.owned_hz==382000000);
    /* Extra system ceiling: no upward write, no loss of the old receipt. */
    put(VISIBLE,"160000000\n");alias_clock("160\n","3\n");put(GMU,"160000000\n");
    assert(!gpu_cap_update(&gpu,1,38,"a") && writes==2);
    status(&gpu,"yielded",160000000);
    assert(gpu_cap_update(&gpu,0,0,"off")==-1 && writes==2);
    put(VISIBLE,"382000000\n");alias_clock("382\n","2\n");put(GMU,"382000000\n");
    assert(gpu_cap_update(&gpu,0,0,"off")==1 && writes==3);
    alias_clock("1200\n","0\n");put(GMU,"1200000000\n");
    status(&gpu,"disabled",1200000000);
    assert(access(LEDGER,F_OK)!=0 && gpu_cap_read(&gpu).min_hz==422000000);
    put(KGSL "/max_pwrlevel","2\n");
    assert(!gpu_cap_update(&gpu,1,38,"a") && writes==3 && !gpu.owned_hz);
    put(KGSL "/max_pwrlevel","0\n");
    put(VISIBLE,"422000000\n");alias_clock("422\n","1\n");
    assert(!gpu_cap_update(&gpu,1,32,"a") && writes==3 && !gpu.owned_hz);
    assert(!strcmp(gpu.reason,"clock_baseline"));
    puts("PASS visible Max: aliases, Boost 422>382, no Min writes, no peer writes, GMU, thermal, restart, release");
}

static void test_kgsl_thermal(void)
{
    struct gpu_cap gpu;
    reset();
    kgsl();
    node_path = KGSL "/max_pwrlevel";
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 82, "b") == 1);
    status(&gpu, "active", 659000000);
    assert(gpu_cap_read(&gpu).current_hz == 659000000);

    /* A lower thermal cap must remain in force after KTU releases its
     * separate request, and a spent ledger must not take it over. */
    put(KGSL "/thermal_pwrlevel", "2\n");
    status(&gpu, "yielded", 400000000);
    assert(gpu_cap_update(&gpu, 1, 82, "b") == 1);
    status(&gpu, "yielded", 400000000);
    assert(gpu_cap_update(&gpu, 1, 82, "b") == 0);
    assert(gpu_cap_update(&gpu, 0, 82, "stop") == 0);
    status(&gpu, "disabled", 400000000);
    assert(writes == 2);
    const char *paths[] = {KGSL "/max_gpuclk", KGSL "/max_pwrlevel", KGSL "/min_pwrlevel", KGSL "/thermal_pwrlevel"};
    const char *values[] = {"820000000\n", "0\n", "3\n", "2\n"};
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        char text[32];
        int fd = __real_open(paths[i], O_RDONLY);
        size_t len = strlen(values[i]);
        assert(fd >= 0 && read(fd, text, sizeof text) == (ssize_t)len && !memcmp(text, values[i], len));
        assert(close(fd) == 0);
    }
    put(KGSL "/gpu_available_frequencies", "820000000 400000000 659000000 300000000\n");
    assert(gpu_cap_probe(&gpu) == -1 && writes == 2); /* reject ambiguous ordering */
}

static void test_yield(void)
{
    struct gpu_cap gpu;
    reset();
    devfreq(GPU);
    init(&gpu);
    external_on_write_open = 1;
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 0 && writes == 0);
    status(&gpu, "yielded", 700000000);
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 0 && writes == 0);
    assert(gpu_cap_update(&gpu, 1, 70, "b") == 1);
    status(&gpu, "active", 500000000);
    put(MAX, "800000000\n");
    status(&gpu, "yielded", 800000000);
    assert(gpu_cap_update(&gpu, 1, 70, "b") == 0 && writes == 1);
    assert(gpu_cap_update(&gpu, 0, 70, "b") == 0 && writes == 1);
    status(&gpu, "yielded", 800000000);
    assert(gpu_cap_update(&gpu, 1, 70, "c") == 1);
    assert(gpu_cap_update(&gpu, 0, 70, "c") == 1);
    status(&gpu, "disabled", 800000000);
}

static void test_recovery(void)
{
    struct gpu_cap gpu;
    reset();
    devfreq(GPU);
    init(&gpu);
    behavior = DEFER;
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 1);
    status(&gpu, "pending", 900000000);
    init(&gpu); /* previous daemon died after the write, before readback */
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 1);
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == -1 && writes == 1);
    settle();
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 0 && writes == 1);
    status(&gpu, "active", 500000000);
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == -1 && writes == 2);
    status(&gpu, "pending", 500000000);
    init(&gpu);
    break_read = 1;
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == -1 && writes == 2);
    status(&gpu, "pending", 0);
    break_read = 0;
    settle();
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == 0 && writes == 2);
    status(&gpu, "disabled", 900000000);
    assert(access(LEDGER, F_OK) != 0);

    behavior = REJECT;
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 3);
    assert(access(LEDGER, F_OK) != 0);
    behavior = OVERRIDE;
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 4);
    status(&gpu, "yielded", 600000000);
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == 0 && writes == 4);
    status(&gpu, "disabled", 600000000);
}

static void test_identity(void)
{
    struct gpu_cap gpu;
    reset();
    devfreq(GPU);
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 1);
    assert(gpu_cap_init(&gpu, LEDGER, BOOT2) == 0);
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == 0 && writes == 1);
    status(&gpu, "disabled", 500000000);

    assert(unlink(LEDGER) == 0);
    put(MAX, "900000000\n");
    init(&gpu);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == 1);
    assert(rename(MAX, MAX ".old") == 0);
    put(MAX, "500000000\n");
    status(&gpu, "unavailable", 500000000);
    assert(gpu_cap_update(&gpu, 0, 70, "exit") == 0 && writes == 2);
    status(&gpu, "disabled", 500000000);
    assert(symlink(MAX ".old", MAX ".link") == 0);
    assert(rename(MAX ".link", MAX) == 0);
    assert(gpu_cap_probe(&gpu) == -1);

    reset();
    devfreq(GPU);
    put(SYS "/foreign", "not a ledger\n");
    assert(symlink(SYS "/foreign", LEDGER) == 0);
    assert(gpu_cap_probe(&gpu) == 0);
    assert(gpu_cap_init(&gpu, LEDGER, BOOT) == -1);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 0);
    assert(unlink(LEDGER) == 0);
    put(LEDGER, "invalid ledger\n");
    assert(gpu_cap_init(&gpu, LEDGER, BOOT) == -1);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 0);
    assert(unlink(LEDGER) == 0);
    assert(gpu_cap_init(&gpu, SYS "/missing/journal", BOOT) == 0);
    assert(gpu_cap_update(&gpu, 1, 70, "a") == -1 && writes == 0);
    status(&gpu, "unavailable", 900000000);
    busy_on_write_open = 1;
    assert(gpu_cap_probe(&gpu) == -1 && writes == 0);
}

int main(void)
{
    test_probe();
    test_caps();
    struct gpu_cap gpu;
    reset(); devfreq(GPU);
    put(GPU "/available_frequencies", "300000000 500000000 659000000 660000000 900000000\n");
    init(&gpu);
    assert(gpu_cap_update_hz(&gpu, 1, 0, "a") == -1 && !writes);
    assert(gpu_cap_update_hz(&gpu, 1, 1, "a") == 0 && !writes);
    status(&gpu, "floor", 900000000);
    assert(gpu_cap_update_hz(&gpu, 1, 659000000, "a") == 1);
    status(&gpu, "active", 659000000); /* no integer % selects this OPP */
    init(&gpu);
    assert(gpu_cap_update_hz(&gpu, 1, 659999999, "a") == 0);
    assert(gpu_cap_update_hz(&gpu, 1, 999999999, "a") == 1);
    status(&gpu, "idle", 900000000);
    put(MAX, "500000000\n");
    assert(gpu_cap_update_hz(&gpu, 1, 659000000, "a") == 0 && writes == 2);
    status(&gpu, "idle", 500000000);
    reset(); kgsl(); node_path=KGSL "/max_pwrlevel"; init(&gpu);
    assert(gpu_cap_update_hz(&gpu, 1, 659000000, "a") == 1);
    put(KGSL "/thermal_pwrlevel", "2\n");
    assert(gpu_cap_update_hz(&gpu, 1, 659000000, "a") == 1);
    status(&gpu, "yielded", 400000000);
    test_kgsl_boost();
    test_kgsl_floor_edges();
    test_gmu_floor();
    test_visible_boost();
    test_kgsl_thermal();
    test_yield();
    test_recovery();
    test_identity();
    assert(nftw(SYS, remove_one, 12, FTW_DEPTH | FTW_PHYS) == 0);
    puts("GPU cap synthetic tests passed");
    return 0;
}
