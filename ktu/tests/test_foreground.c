// SPDX-License-Identifier: GPL-3.0-or-later
// Directly exercise the daemon with a private fake proc tree. No real sysfs access.
#define KTU_FG_APP "hint"
#define KTU_FG_PUSH "legacy"
#define KTU_FG_PUSH_ALT "alternate"
#define KTU_TOP_APP_PROCS "group"
#define KTU_TOP_APP_TASKS "tasks"
#define KTU_TOP_APP_PROC_ROOT "."
#define main original_powerd_main
#include "../src/ktuned_powerd.c"
#undef main
#include <assert.h>

static void put(const char *path, const char *value)
{
    FILE *f = fopen(path, "w");
    assert(f && fputs(value, f) >= 0 && fclose(f) == 0);
}
static int cases;
static void check(const char *name, const char *source, int confirmed)
{
    detect_foreground();
    assert(!strcmp(g_fg, name));
    assert(!strcmp(g_fg_src, source));
    assert(g_fg_confirmed_for_game == confirmed);
    cases++;
}
int main(void)
{
    char dir[] = "/tmp/ktu-fg-XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    assert(!mkdir("1", 0700) && !mkdir("2", 0700) && !mkdir("3", 0700));
    put("1/cmdline", "com.test.chat"); put("2/cmdline", "com.oplus.keyboard");
    put("3/cmdline", "com.tencent.qqpinyin");
    put("group", "2\n3\n1\n"); put("legacy", "com.test.old\n");
    check("com.test.chat", "top_app_cpuset", 1);
    put("hint", "com.test.game"); check("com.test.game", "freqcap_accessibility", 1);
    put("hint", "com.test.game:remote\r\n"); check("com.test.game", "freqcap_accessibility", 1);
    const char *bad[] = {"com.test.game:remote\ncom.test.other\n", "com.test.game:\n",
        "com.test.game:../bad", "com.test.game:foo:bar", "com.test.game\n\n", "com.1bad"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        put("hint", bad[i]); check("com.test.chat", "top_app_cpuset", 1);
    }
    put("hint", "com.test.game");
    struct timespec old[2] = {{.tv_sec = 1}, {.tv_sec = 1}};
    assert(!utimensat(AT_FDCWD, "hint", old, 0));
    check("com.test.chat", "top_app_cpuset", 1);
    put("2/cmdline", "com.test.other"); put("tasks", "1\n");
    check("", "", 0); // Ambiguity must never fall through to tasks or shared storage.
    assert(!unlink("group")); check("com.test.chat", "top_app_cpuset", 1);
    put("1/cmdline", "com.test.chat:sub"); check("com.test.chat", "top_app_cpuset", 0);
    assert(!unlink("tasks")); check("com.test.old", "freqcap_legacy", 0);
    assert(!unlink("legacy")); check("", "", 0);
    put("conf", "FG_IGNORE_PKGS=com.test.chat\n"); load_conf("conf", &g_c);
    assert(foreground_blacklisted("com.test.chat"));
    put("conf", "INTERVAL=3\n"); load_conf("conf", &g_c);
    assert(!foreground_blacklisted("com.test.chat"));
    assert(!unlink("conf") && !unlink("hint"));
    assert(!unlink("1/cmdline") && !unlink("2/cmdline") && !unlink("3/cmdline"));
    assert(!rmdir("1") && !rmdir("2") && !rmdir("3"));
    assert(!chdir("/") && !rmdir(dir));
    printf("FOREGROUND_OK %d cases + config reload\n", cases);
    return 0;
}
