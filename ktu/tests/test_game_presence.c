/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tests the real scanner with synthetic proc records, never real /proc. */
#define _GNU_SOURCE
#include "../src/game_presence.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void put(const char *root, const char *file, const char *v, size_t n)
{
    char path[1024];
    int len = snprintf(path, sizeof path, "%s/%s", root, file);
    assert(len > 0 && (size_t)len < sizeof path);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(v, 1, n, f) == n && fclose(f) == 0);
}

static void make_pid(const char *root, const char *n)
{
    char path[1024];
    int len = snprintf(path, sizeof path, "%s/%s", root, n);
    assert(len > 0 && (size_t)len < sizeof path && mkdir(path, 0700) == 0);
}

static bool matches(const char *pkg, void *ctx)
{
    return *(int *)ctx && (!strcmp(pkg, "com.test.main") || !strcmp(pkg, "com.test.second"));
}

#define TEXT(root,file,lit) put(root,file,lit,sizeof(lit) - 1)
#define STAT(pid,state,start) pid " (game ) thread) " state " 1 0 0 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 " start " 0\n"
#define NEXT(ms) game_presence_update(&p, argv[1], ms, matches, &enabled)

int main(int argc, char **argv)
{
    assert(argc == 2);
    struct game_presence p = {0};
    int enabled = 1;
    make_pid(argv[1], "42");
    TEXT(argv[1], "42/cmdline", "com.test.main\0rest");
    TEXT(argv[1], "42/stat", STAT("42", "S", "200"));
    TEXT(argv[1], "42/oom_score_adj", "899\n");
    assert(NEXT(1000) && p.pid == 42 && p.start == 200);
    TEXT(argv[1], "42/stat", STAT("42", "R", "250"));
    assert(NEXT(1001) && p.pid == 42 && p.start == 250); /* PID reused, independently reverified. */
    make_pid(argv[1], "43");
    TEXT(argv[1], "43/cmdline", "com.test.second\0");
    TEXT(argv[1], "43/stat", STAT("43", "S", "300"));
    TEXT(argv[1], "43/oom_score_adj", "100\n");
    TEXT(argv[1], "42/oom_score_adj", "900\n");
    assert(NEXT(1002) && p.pid == 43 && p.start == 300); /* No one-poll drop with another game running. */
    TEXT(argv[1], "43/stat", STAT("43", "Z", "300"));
    assert(!NEXT(1003) && p.pid == 0 && !p.pkg[0]);
    TEXT(argv[1], "42/oom_score_adj", "100\n");
    TEXT(argv[1], "42/cmdline", "com.test.main:remote\0");
    assert(!NEXT(5000));
    TEXT(argv[1], "42/cmdline", "com.test.main"); /* Truncated argv[0]. */
    assert(!NEXT(9000));
    TEXT(argv[1], "42/cmdline", "com.test.main\0");
    TEXT(argv[1], "42/stat", STAT("45", "S", "250"));
    assert(!NEXT(13000));
    TEXT(argv[1], "42/stat", "42 (game) S x 0 0 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 250 0\n");
    assert(!NEXT(17000));
    TEXT(argv[1], "42/stat", STAT("42", "t", "250"));
    assert(!NEXT(21000));
    TEXT(argv[1], "42/stat", STAT("42", "D", "250"));
    TEXT(argv[1], "42/oom_score_adj", "100\0bad");
    assert(!NEXT(25000));
    TEXT(argv[1], "42/oom_score_adj", "100\n");
    assert(!NEXT(25001)); /* No rescan for a short non-match interval. */
    assert(NEXT(29000) && p.pid == 42);
    enabled = 0;
    assert(!NEXT(29001)); /* Positive observations are never reused blindly. */
    puts("PASS game presence: two games, PID reuse, cached/zombie/stopped/bad samples, no positive cache");
}
