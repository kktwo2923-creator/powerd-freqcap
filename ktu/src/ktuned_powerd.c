// SPDX-License-Identifier: GPL-2.0
// KTU: drop-in powerd core for powerd_freqcap.
// Foreground detection is owned by FreqCap; CPU control is a relinquishable max ceiling only.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <time.h>
#include <dirent.h>
#include <sys/inotify.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <stdarg.h>

#include "walt_cap.h"
#include "device_info.h"
#include "version.h"

#define MAX_POL 8
#define VERSION KTU_BUILD
#define FG_TTL_SEC 15
#ifndef KTU_FG_PUSH
#define KTU_FG_PUSH "/sdcard/Android/FreqCap/topapp.txt"
#endif
#ifndef KTU_FG_PUSH_ALT
#define KTU_FG_PUSH_ALT "/storage/emulated/0/Android/FreqCap/topapp.txt"
#endif

enum limit_mode { LIMIT_ADVANCED, LIMIT_BASIC, LIMIT_OFF };
#ifndef KTU_CPU_ROOT
#define KTU_CPU_ROOT "/sys/devices/system/cpu"
#endif
#ifndef KTU_WALT_CAP_NODE
#define KTU_WALT_CAP_NODE "/proc/sys/walt/sched_high_perf_cluster_freq_cap"
#endif

struct conf {
    int interval_sec;
    int pct_big, pct_mid2, pct_mid, pct_little;
    int dry_run;
    char config[256];
    char module_dir[256];
    char log_level[16];
    char fg_ignore_pkgs[2048];
    int scene_enabled;
    int walt_cap_enabled;
    enum limit_mode limit_mode;
};

struct policy {
    int id;
    char max_path[160];
    char min_path[160];
    unsigned long avail_max;
    unsigned long avail[64];
    int navail;
    unsigned long limit;
    unsigned long baseline_max;
    unsigned long owned_max;
    unsigned long last_observed_max;
    unsigned long writes;
    int owns_cap;
    char yielded_context[160];
};

static struct conf g_c;
static struct policy g_pol[MAX_POL];
static int g_npol;
static volatile sig_atomic_t g_stop;

static char g_fg[128];
static char g_fg_src[32];
static char g_fg_prev[128];
static char g_games[4096];
static char g_games_path[512];
static time_t g_games_mtime;

static struct {
    int static_pct, camera_pct, nav_pct, reading_pct;
    int social_pct, music_pct, media_pct, interactive_pct;
    char camera_pkgs[2048], nav_pkgs[2048], reading_pkgs[2048];
    char social_pkgs[2048], music_pkgs[2048], media_pkgs[2048];
} g_scene;

static int g_is_game;
static int g_screen_on = 1;
static char g_scene_name[32];
static char g_log_path[512];
static char g_cap_journal_path[512];
static unsigned int g_config_generation;
static long long g_config_stamp;
static struct walt_cap g_walt_cap;
static int g_walt_order[MAX_POL];
static int g_walt_cap_ready, g_walt_order_ready, g_walt_order_count;
static long long g_walt_retry_at;

static struct device_info g_dev;
static int g_dev_ok;
static int g_lock_fd = -1;
static char g_exe[512];

static void mkdir_p(const char *path);
static int read_all(const char *path, char *buf, size_t n);

static int daemon_lock(void)
{
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s/powerd.lock", g_c.module_dir);
    mkdir_p(dir);
    snprintf(path, sizeof path, "%s/owner", dir);
    g_lock_fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (g_lock_fd < 0) return -1;
    if (flock(g_lock_fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        close(g_lock_fd);
        g_lock_fd = -1;
        errno = e;
        return -1;
    }
    return 0;
}

static void daemon_unlock(void)
{
    if (g_lock_fd >= 0) { close(g_lock_fd); g_lock_fd = -1; }
}

struct daemon_ref { pid_t pid; unsigned long long start; };

static unsigned long long proc_start(pid_t pid)
{
    char path[64], buf[2048];
    snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
    if (read_all(path, buf, sizeof buf) != 0) return 0;
    char *p = strrchr(buf, ')'); /* comm can contain spaces and parentheses */
    if (!p || p[1] != ' ' || !p[2] || p[2] == 'Z' || p[2] == 'X') return 0;
    p += 2; /* field 3 */
    for (int i = 3; i < 22; ++i) {
        p = strchr(p, ' ');
        if (!p) return 0;
        while (*p == ' ') ++p;
    }
    return strtoull(p, NULL, 10);
}

static int daemon_matches(struct daemon_ref ref)
{
    if (!ref.start || proc_start(ref.pid) != ref.start || !g_exe[0]) return 0;
    char path[64], exe[544];
    snprintf(path, sizeof path, "/proc/%ld/exe", (long)ref.pid);
    ssize_t n = readlink(path, exe, sizeof exe - 1);
    if (n < 0 || (size_t)n >= sizeof exe - 1) return 0;
    exe[n] = '\0';
    size_t len = strlen(g_exe);
    return !strncmp(exe, g_exe, len) && (!exe[len] || !strcmp(exe + len, " (deleted)"));
}

static int running_daemon(struct daemon_ref *out)
{
    char path[512], buf[128], extra;
    long pid;
    struct daemon_ref ref;
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    if (read_all(path, buf, sizeof buf) != 0 ||
        sscanf(buf, "%ld %llu %c", &pid, &ref.start, &extra) != 2 || pid <= 1 || pid > INT_MAX)
        return 0;
    ref.pid = (pid_t)pid;
    if (!daemon_matches(ref)) return 0;
    if (out) *out = ref;
    return 1;
}

static int signal_daemon(struct daemon_ref ref)
{
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
    int fd = (int)syscall(SYS_pidfd_open, ref.pid, 0);
    if (fd >= 0) {
        int rc = daemon_matches(ref) ? (int)syscall(SYS_pidfd_send_signal, fd, SIGTERM, NULL, 0) : 0;
        int e = errno;
        close(fd);
        if (!rc || e == ESRCH) return 0;
        if (e != ENOSYS && e != EPERM && e != EINVAL) { errno = e; return -1; }
    }
#endif
    if (!daemon_matches(ref) || kill(ref.pid, SIGTERM) == 0 || errno == ESRCH) return 0;
    return -1;
}

/* Keep the lock through shutdown recovery or startup. Never SIGKILL a
 * daemon which might still be restoring its caps. */
static int take_daemon_lock(int replace)
{
    struct daemon_ref signalled = {0};
    for (int i = 0; i < (replace ? 200 : 1); ++i) {
        int locked = daemon_lock() == 0;
        if (!locked && errno != EWOULDBLOCK && errno != EAGAIN) return -1;
        struct daemon_ref ref;
        int running = running_daemon(&ref);
        if (locked && !running) return 0;
        if (locked) daemon_unlock();
        if (!replace) { errno = EBUSY; return -1; }
        if (running && (ref.pid != signalled.pid || ref.start != signalled.start)) {
            if (signal_daemon(ref) != 0) return -1;
            signalled = ref;
        }
        if (g_stop) { errno = EINTR; return -1; }
        usleep(100000);
    }
    errno = ETIMEDOUT;
    return -1;
}

static void log_msg(const char *fmt, ...)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(stderr, "[%s] ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long long config_stamp(const struct stat *st)
{
    return (long long)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
}

static int read_all(const char *path, char *buf, size_t n)
{
    if (!buf || n < 2) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    int e = errno;
    close(fd);
    if (r < 0) { errno = e; return -1; }
    buf[r] = 0;
    return 0;
}

static unsigned long read_ul(const char *path)
{
    char buf[64];
    if (read_all(path, buf, sizeof buf) != 0) return 0;
    return strtoul(buf, NULL, 10);
}

static int write_ul(const char *path, unsigned long value)
{
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%lu\n", value);
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_TRUNC);
    if (fd < 0) return -1;
    ssize_t w;
    do { w = write(fd, buf, (size_t)len); } while (w < 0 && errno == EINTR);
    int e = errno;
    close(fd);
    if (w != len) { errno = e; return -1; }
    return 0;
}

static void mkdir_p(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

static int write_text(const char *path, const char *text)
{
    char tmp[560];
    int n = snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof tmp) { errno = ENAMETOOLONG; return -1; }
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) return -1;
    const size_t size = strlen(text);
    size_t off = 0;
    int err = fchmod(fd, 0644) != 0 ? errno : 0;
    while (!err && off < size) {
        ssize_t w = write(fd, text + off, size - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { err = w < 0 ? errno : EIO; break; }
        off += (size_t)w;
    }
    if (close(fd) != 0 && !err) err = errno;
    if (!err && rename(tmp, path) != 0) err = errno;
    if (!err) return 0;
    unlink(tmp);
    errno = err;
    return -1;
}

static void trim_value(char *v)
{
    while (*v == ' ' || *v == '\t') memmove(v, v + 1, strlen(v));
    size_t n = strlen(v);
    while (n && (v[n - 1] == '\n' || v[n - 1] == '\r' ||
                 v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = 0;
    if (n >= 2 && ((v[0] == '"' && v[n - 1] == '"') ||
                   (v[0] == '\'' && v[n - 1] == '\''))) {
        memmove(v, v + 1, n - 2);
        v[n - 2] = 0;
    }
}

static int valid_package_name(const char *p)
{
    if (!p || !*p || strlen(p) > 255 || !strchr(p, '.')) return 0;
    int segment_start = 1;
    for (const unsigned char *s = (const unsigned char *)p; *s; s++) {
        if (*s == '.') {
            if (segment_start) return 0;
            segment_start = 1;
            continue;
        }
        int alpha = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z');
        if (segment_start ? !alpha :
            !(alpha || *s == '_' || (*s >= '0' && *s <= '9'))) return 0;
        segment_start = 0;
    }
    return !segment_start;
}

static int match_pattern(const char *pat, const char *text)
{
    const char *star = NULL, *mark = NULL;
    while (*text) {
        if (*pat == '?' || *pat == *text) { pat++; text++; }
        else if (*pat == '*') { star = pat++; mark = text; if (!*pat) return 1; }
        else if (star) { pat = star + 1; text = ++mark; }
        else return 0;
    }
    while (*pat == '*') pat++;
    return *pat == 0;
}

static int list_matches(const char *list, const char *pkg)
{
    if (!list || !*list || !pkg || !*pkg) return 0;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ",; \t", &save); t;
         t = strtok_r(NULL, ",; \t", &save)) {
        if (match_pattern(t, pkg)) return 1;
    }
    return 0;
}

static void load_conf(const char *path, struct conf *c)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    int walt_cap_enabled = 1;
    enum limit_mode mode = LIMIT_ADVANCED;
    char line[8192];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        char *hash = strchr(v, '#');
        if (hash && hash != v && hash[-1] != '"' && hash[-1] != '\'') *hash = 0;
        trim_value(k); trim_value(v);
        if (!strcmp(k, "INTERVAL")) c->interval_sec = atoi(v);
        else if (!strcmp(k, "CPU_PCT_BIG")) c->pct_big = atoi(v);
        else if (!strcmp(k, "CPU_PCT_MID2")) c->pct_mid2 = atoi(v);
        else if (!strcmp(k, "CPU_PCT_MID")) c->pct_mid = atoi(v);
        else if (!strcmp(k, "CPU_PCT_LITTLE")) c->pct_little = atoi(v);
        else if (!strcmp(k, "SCENE_ENABLED")) c->scene_enabled = atoi(v);
        else if (!strcmp(k, "LIMIT_MODE")) {
            if (!strcmp(v, "off")) mode = LIMIT_OFF;
            else if (!strcmp(v, "basic")) mode = LIMIT_BASIC;
            else if (!strcmp(v, "advanced") || !strcmp(v, "scene")) mode = LIMIT_ADVANCED;
        }
        else if (!strcmp(k, "WALT_CAP_ENABLED")) walt_cap_enabled = !strcmp(v, "1");
        else if (!strcmp(k, "SCENE_STATIC_PCT")) g_scene.static_pct = atoi(v);
        else if (!strcmp(k, "SCENE_CAMERA_PCT")) g_scene.camera_pct = atoi(v);
        else if (!strcmp(k, "SCENE_NAV_PCT")) g_scene.nav_pct = atoi(v);
        else if (!strcmp(k, "SCENE_READING_PCT")) g_scene.reading_pct = atoi(v);
        else if (!strcmp(k, "SCENE_SOCIAL_PCT")) g_scene.social_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MUSIC_PCT")) g_scene.music_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MEDIA_PCT")) g_scene.media_pct = atoi(v);
        else if (!strcmp(k, "SCENE_INTERACTIVE_PCT")) g_scene.interactive_pct = atoi(v);
        else if (!strcmp(k, "SCENE_CAMERA_PKGS")) snprintf(g_scene.camera_pkgs, sizeof g_scene.camera_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_NAV_PKGS")) snprintf(g_scene.nav_pkgs, sizeof g_scene.nav_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_READING_PKGS")) snprintf(g_scene.reading_pkgs, sizeof g_scene.reading_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_SOCIAL_PKGS")) snprintf(g_scene.social_pkgs, sizeof g_scene.social_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_MUSIC_PKGS")) snprintf(g_scene.music_pkgs, sizeof g_scene.music_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_MEDIA_PKGS")) snprintf(g_scene.media_pkgs, sizeof g_scene.media_pkgs, "%s", v);
        else if (!strcmp(k, "FG_IGNORE_PKGS")) snprintf(c->fg_ignore_pkgs, sizeof c->fg_ignore_pkgs, "%s", v);
        else if (!strcmp(k, "GAMES")) snprintf(g_games, sizeof g_games, "%s", v);
    }
    if (!ferror(f)) {
        c->walt_cap_enabled = walt_cap_enabled;
        c->limit_mode = mode;
    }
    fclose(f);
}

static void load_games_file(void)
{
    if (!g_games_path[0]) return;
    struct stat st;
    if (stat(g_games_path, &st) != 0) { g_games[0] = 0; g_games_mtime = 0; return; }
    if (st.st_mtime == g_games_mtime) return;
    FILE *f = fopen(g_games_path, "r");
    if (!f) return;
    g_games[0] = 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        trim_value(line);
        if (!line[0] || !valid_package_name(line)) continue;
        size_t used = strlen(g_games), left = sizeof g_games - used;
        if (left > 2) snprintf(g_games + used, left, "%s%s", used ? " " : "", line);
    }
    fclose(f);
    g_games_mtime = st.st_mtime;
    g_config_generation++;
}

static void discover(void)
{
    g_npol = 0;
    for (int id = 0; id < 32 && g_npol < MAX_POL; id++) {
        char dir[128], path[160], buf[2048];
        snprintf(dir, sizeof dir, "%s/cpufreq/policy%d", KTU_CPU_ROOT, id);
        if (access(dir, F_OK) != 0) continue;
        struct policy *p = &g_pol[g_npol];
        memset(p, 0, sizeof *p);
        p->id = id;
        snprintf(p->max_path, sizeof p->max_path, "%s/scaling_max_freq", dir);
        snprintf(p->min_path, sizeof p->min_path, "%s/scaling_min_freq", dir);
        snprintf(path, sizeof path, "%s/scaling_available_frequencies", dir);
        if (read_all(path, buf, sizeof buf) == 0) {
            char *save = NULL;
            for (char *t = strtok_r(buf, " \n\t", &save); t; t = strtok_r(NULL, " \n\t", &save)) {
                unsigned long v = strtoul(t, NULL, 10);
                if (v > p->avail_max) p->avail_max = v;
                if (p->navail < 64) p->avail[p->navail++] = v;
            }
            for (int a = 0; a < p->navail; a++) for (int b = a + 1; b < p->navail; b++)
                if (p->avail[b] < p->avail[a]) { unsigned long t = p->avail[a]; p->avail[a] = p->avail[b]; p->avail[b] = t; }
        }
        if (!p->avail_max) { snprintf(path, sizeof path, "%s/cpuinfo_max_freq", dir); p->avail_max = read_ul(path); }
        if (p->avail_max) g_npol++;
    }
    for (int a = 0; a < g_npol; a++) for (int b = a + 1; b < g_npol; b++)
        if (g_pol[b].avail_max < g_pol[a].avail_max) { struct policy t = g_pol[a]; g_pol[a] = g_pol[b]; g_pol[b] = t; }
}

static int list_contains(const char *list, const char *pkg)
{
    if (!list || !*list || !pkg || !*pkg) return 0;
    char tmp[4096]; snprintf(tmp, sizeof tmp, "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ",; \t", &save); t; t = strtok_r(NULL, ",; \t", &save))
        if (!strcmp(t, pkg)) return 1;
    return 0;
}

static int foreground_blacklisted(const char *pkg)
{
    static const char *rules[] = {
        "com.android.systemui", "com.oplus.systemui", "com.coloros.systemui",
        "com.android.launcher*", "com.miui.home", "com.coloros.launcher",
        "com.oneplus.launcher", "com.oplus.launcher", "com.google.android.apps.nexuslauncher",
        "com.bbk.launcher2", "com.huawei.android.launcher", "com.sec.android.app.launcher",
        "com.android.inputmethod.*", "com.oplus.keyboard", "com.baidu.input*",
        "com.sohu.inputmethod.*", "com.tencent.qqpinyin", "com.iflytek.inputmethod*",
        "com.google.android.inputmethod.*", "com.android.phone",
"com.oplus.games", "com.coloros.gamespace*",
        "com.oplus.cosa", "com.coloros.assistantscreen", "com.oplus.ttsaccessibilityengine",
    };
    if (!pkg || !*pkg) return 1;
    for (size_t i = 0; i < sizeof rules / sizeof rules[0]; i++)
        if (match_pattern(rules[i], pkg)) return 1;
    return list_matches(g_c.fg_ignore_pkgs, pkg);
}

static int helper_process(const char *pkg)
{
    static const char *fragments[] = {"systemui", "system_server", "surfaceflinger", "providers",
        "android.process", "ttsengine", "ttsaccessibility", "accessibilityengine", "accessibilityservice"};
    if (!valid_package_name(pkg)) return 1;
    for (size_t i = 0; i < sizeof fragments / sizeof fragments[0]; i++)
        if (strstr(pkg, fragments[i])) return 1;
    if (!strncmp(pkg, "com.baidu.input", 15) || strstr(pkg, ".inputmethod")) return 1;
    return 0;
}

static int read_fresh_push(const char *path, char *out, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size >= (off_t)n) { close(fd); return -1; }
    long long stamp = (long long)st.st_mtime * 1000LL;
    long long age = (long long)time(NULL) * 1000LL - stamp;
    if (age < -1000 || age >= FG_TTL_SEC * 1000LL) { close(fd); return -1; }
    ssize_t r;
    do { r = read(fd, out, n - 1); } while (r < 0 && errno == EINTR);
    close(fd);
    if (r <= 0 || r != st.st_size) return -1;
    out[r] = 0; trim_value(out);
    char *colon = strchr(out, ':'); if (colon) *colon = 0;
    return valid_package_name(out) ? 0 : -1;
}

static int scan_cgroup(const char *path, char *out, size_t n)
{
    char buf[65536];
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used < sizeof buf - 1) {
        ssize_t r = read(fd, buf + used, sizeof buf - 1 - used);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { close(fd); return -1; }
        if (!r) break;
        used += (size_t)r;
    }
    char extra; ssize_t more = read(fd, &extra, 1); close(fd);
    if (more > 0) return -3; /* Full candidate list required before accepting a fallback. */
    buf[used] = 0;
    char found[256] = {0};
    char *save = NULL;
    for (char *t = strtok_r(buf, "\n", &save); t; t = strtok_r(NULL, "\n", &save)) {
        char *end = NULL; long pid = strtol(t, &end, 10);
        if (end == t || *end || pid <= 0 || pid > 4194304) continue;
        char proc[64], cmd[256]; snprintf(proc, sizeof proc, "/proc/%ld/cmdline", pid);
        if (read_all(proc, cmd, sizeof cmd) != 0) continue;
        char *colon = strchr(cmd, ':'); if (colon) *colon = 0;
        if (helper_process(cmd)) continue;
        if (!found[0]) snprintf(found, sizeof found, "%s", cmd);
        else if (strcmp(found, cmd)) return -2; /* Multi-package cpuset is ambiguous. */
    }
    if (!found[0]) return -1;
    snprintf(out, n, "%s", found);
    return 0;
}

static int read_top_app(char *out, size_t n)
{
    /* cgroup.procs wins; tasks is only the missing/empty-node fallback. */
    int r = scan_cgroup("/dev/cpuset/top-app/cgroup.procs", out, n);
    if (r == -1) r = scan_cgroup("/dev/cpuset/top-app/tasks", out, n);
    return r;
}

static void detect_foreground(void)
{
    char buf[256];
    static const char *paths[] = {
        KTU_FG_PUSH,
        KTU_FG_PUSH_ALT,
    };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        if (read_fresh_push(paths[i], buf, sizeof buf) == 0) {
            snprintf(g_fg, sizeof g_fg, "%s", buf);
            snprintf(g_fg_src, sizeof g_fg_src, "freqcap_accessibility");
            (void)time(NULL);
            return;
        }
    }
    if (read_top_app(buf, sizeof buf) == 0) {
        snprintf(g_fg, sizeof g_fg, "%s", buf);
        snprintf(g_fg_src, sizeof g_fg_src, "top_app_cpuset");
        return;
    }
    g_fg[0] = g_fg_src[0] = 0;
}

static int in_game_list(const char *pkg)
{
    return list_contains(g_games, pkg);
}

static int pkg_in_list(const char *list, const char *pkg)
{
    return list_contains(list, pkg);
}

static int scene_pct(void)
{
    snprintf(g_scene_name, sizeof g_scene_name, "interactive");
    const char *pkg = g_fg;
    if (pkg[0] && foreground_blacklisted(pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "blacklist");
        return 100;
    }
    if (pkg[0] && in_game_list(pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "game");
        return 100;
    }
    if (g_c.limit_mode == LIMIT_BASIC) {
        snprintf(g_scene_name, sizeof g_scene_name, "basic");
        return 100;
    }
    if (!g_c.scene_enabled) return 100;
    if (!g_screen_on) {
        snprintf(g_scene_name, sizeof g_scene_name, "static");
        return g_scene.static_pct;
    }
    if (!pkg[0]) {
        snprintf(g_scene_name, sizeof g_scene_name, "unknown");
        return g_scene.interactive_pct;
    }
    if (pkg_in_list(g_scene.media_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "media"); return g_scene.media_pct;
    }
    if (pkg_in_list(g_scene.music_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "music"); return g_scene.music_pct;
    }
    if (pkg_in_list(g_scene.social_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "social"); return g_scene.social_pct;
    }
    if (pkg_in_list(g_scene.reading_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "reading"); return g_scene.reading_pct;
    }
    if (pkg_in_list(g_scene.nav_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "navigation"); return g_scene.nav_pct;
    }
    if (pkg_in_list(g_scene.camera_pkgs, pkg)) {
        snprintf(g_scene_name, sizeof g_scene_name, "camera"); return g_scene.camera_pct;
    }
    return g_scene.interactive_pct;
}

static int pct_for_index(int idx, int total)
{
    if (total <= 1) return g_c.pct_big > 0 ? g_c.pct_big : 100;
    if (idx == total - 1) return g_c.pct_big;
    if (idx == 0) return g_c.pct_little;
    if (idx == total - 2) return g_c.pct_mid2 ? g_c.pct_mid2 : g_c.pct_mid;
    if (idx == total - 3) return g_c.pct_mid;
    return g_c.pct_little;
}

static unsigned long snap_limit(const struct policy *p, unsigned long value)
{
    if (!p->navail) return value;
    unsigned long best = p->avail[0];
    for (int i = 0; i < p->navail; i++) if (p->avail[i] <= value) best = p->avail[i];
    return best;
}

static void compute_limits(void)
{
    int scene = scene_pct();
    for (int i = 0; i < g_npol; i++) {
        int pct = pct_for_index(i, g_npol) * scene / 100;
        if (!strcmp(g_scene_name, "game") || !strcmp(g_scene_name, "blacklist")) pct = 100;
        if (pct <= 0) pct = 1;
        if (pct > 100) pct = 100;
        unsigned long v = g_pol[i].avail_max * (unsigned long)pct / 100UL;
        g_pol[i].limit = snap_limit(&g_pol[i], v);
    }
}

static int screen_is_on(void)
{
    DIR *d = opendir("/sys/class/backlight");
    int readable = 0, lit = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            char path[256], buf[32], power_path[256], power[32];
            snprintf(path, sizeof path, "/sys/class/backlight/%s/brightness", e->d_name);
            if (read_all(path, buf, sizeof buf) == 0) {
                readable = 1;
                int panel_lit = strtoul(buf, NULL, 10) > 0;
                snprintf(power_path, sizeof power_path, "/sys/class/backlight/%s/bl_power", e->d_name);
                if (read_all(power_path, power, sizeof power) == 0) { trim_value(power); if (strcmp(power, "0")) panel_lit = 0; }
                if (panel_lit) lit = 1;
            }
        }
        closedir(d);
        if (readable) return lit;
    }
    static const char *dpms[] = {"/sys/class/drm/card0-eDP-1/dpms", "/sys/class/drm/card0-DSI-1/dpms", NULL};
    for (int i = 0; dpms[i]; i++) { char buf[32]; if (read_all(dpms[i], buf, sizeof buf) == 0) { trim_value(buf); return !strcmp(buf, "On"); } }
    return 1;
}

static void save_cap_journal(void)
{
    if (g_c.dry_run || !g_cap_journal_path[0]) return;
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", g_cap_journal_path);
    FILE *f = fopen(tmp, "w"); if (!f) return;
    for (int i = 0; i < g_npol; i++) if (g_pol[i].baseline_max)
        fprintf(f, "policy%d=%lu %lu %d %s\n", g_pol[i].id, g_pol[i].baseline_max,
                g_pol[i].owned_max, g_pol[i].owns_cap,
                g_pol[i].yielded_context[0] ? g_pol[i].yielded_context : "-");
    fclose(f); rename(tmp, g_cap_journal_path);
}

static void load_cap_journal(void)
{
    FILE *f = fopen(g_cap_journal_path, "r"); if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        int id = -1, owns = 0; unsigned long base = 0, owned = 0; char ctx[160] = "";
        if (sscanf(line, "policy%d=%lu %lu %d %159s", &id, &base, &owned, &owns, ctx) < 4) continue;
        for (int i = 0; i < g_npol; i++) if (g_pol[i].id == id) {
            unsigned long cur = read_ul(g_pol[i].max_path);
            g_pol[i].baseline_max = base;
            if (owns && cur == owned) { g_pol[i].owns_cap = 1; g_pol[i].owned_max = owned; }
            else if (cur) { g_pol[i].baseline_max = cur; g_pol[i].owns_cap = 0; g_pol[i].owned_max = 0; }
            if (ctx[0] && strcmp(ctx, "-")) snprintf(g_pol[i].yielded_context, sizeof g_pol[i].yielded_context, "%s", ctx);
        }
    }
    fclose(f);
}

static int release_owned_caps(void)
{
    if (g_c.dry_run) return 0;
    int pending = 0;
    for (int i = 0; i < g_npol; i++) {
        struct policy *p = &g_pol[i];
        if (!p->owns_cap || !p->owned_max) continue;
        unsigned long cur = read_ul(p->max_path), mn = read_ul(p->min_path);
        if (!cur) { pending = 1; continue; }
        if (cur == p->owned_max && p->baseline_max > cur) {
            if ((mn && p->baseline_max < mn) || write_ul(p->max_path, p->baseline_max) != 0) {
                pending = 1; continue;
            }
            cur = read_ul(p->max_path);
            if (!cur || cur == p->owned_max) { pending = 1; continue; }
            log_msg("policy%d restore scaling_max_freq %lu -> %lu", p->id, p->owned_max, cur);
        }
        p->baseline_max = cur;
        p->last_observed_max = cur;
        p->owns_cap = 0; p->owned_max = 0;
    }
    save_cap_journal();
    if (pending) log_msg("CPU 上限恢复未确认，保留账本");
    return pending ? -1 : 0;
}

static void current_context(char *out, size_t n)
{
    snprintf(out, n, "%s|%s|%u", g_fg[0] ? g_fg : "-", g_scene_name, g_config_generation);
}

static void init_walt_cap(void)
{
    char path[512], boot[64];
    if (g_c.dry_run) return;
    snprintf(path, sizeof path, "%s/powerd.walt-ledger", g_c.module_dir);
    if (read_all("/proc/sys/kernel/random/boot_id", boot, sizeof boot) == 0) {
        trim_value(boot);
        g_walt_cap_ready = walt_cap_init(&g_walt_cap, path, boot) == 0;
    }
    if (!g_walt_cap_ready && g_c.walt_cap_enabled)
        log_msg("WALT cap: 无法初始化恢复账本，跳过");
}

static unsigned int live_walt_target(const struct policy *p)
{
    /* Never turn the WALT layer into a second enforcer after cpufreq yielded.
     * Use a verified, KTU-owned scaling_max_freq, not the requested ceiling. */
    if (!p->owns_cap) return 0;
    unsigned long max = read_ul(p->max_path), min = read_ul(p->min_path);
    if (!min || max <= min || max != p->owned_max || max >= p->baseline_max || max > INT_MAX)
        return 0;
    char path[192], gov[32];
    snprintf(path, sizeof path, "%s/cpufreq/policy%d/scaling_governor", KTU_CPU_ROOT, p->id);
    if (read_all(path, gov, sizeof gov) != 0) return 0;
    trim_value(gov);
    return strcmp(gov, "walt") == 0 ? (unsigned int)max : 0;
}

static int apply_walt_cap(int running)
{
    if (!g_walt_cap_ready || g_c.dry_run) return 0;
    char context[WALT_CAP_CONTEXT];
    current_context(context, sizeof context);
    unsigned int targets[MAX_POL] = {0};
    int any = 0;
    if (running && (!strcmp(g_scene_name, "game") || !strcmp(g_scene_name, "blacklist"))) return 0;
    if (running && g_c.walt_cap_enabled) {
        for (int i = 0; i < g_npol; i++) {
            targets[i] = live_walt_target(&g_pol[i]);
            any |= targets[i] != 0;
        }
    }
    unsigned int ordered[MAX_POL];
    const unsigned int *want = NULL;
    long long now = now_ms();
    if (any && now >= g_walt_retry_at) {
        if (!g_walt_order_ready) {
            int ids[MAX_POL];
            for (int i = 0; i < g_npol; i++) ids[i] = g_pol[i].id;
            g_walt_order_ready = walt_cap_policy_order(KTU_CPU_ROOT, ids, g_npol,
                                                       g_walt_order) == 0;
            g_walt_order_count = g_npol;
        }
        if (g_walt_order_ready && g_walt_order_count == g_npol) {
            for (int i = 0; i < g_npol; i++) ordered[i] = targets[g_walt_order[i]];
            want = ordered;
        } else {
            g_walt_retry_at = now + 10000;
        }
    } else if (any) {
        return 0;
    }
    int rc = walt_cap_update(&g_walt_cap, KTU_WALT_CAP_NODE, want, g_npol, context);
    if (rc > 0) log_msg("WALT high_perf cap: %s", want ? "同步上限" : "恢复原配置");
    if (rc < 0 && want) g_walt_retry_at = now + 10000;
    if (rc < 0 && !running) log_msg("WALT high_perf cap: 恢复未确认，保留账本");
    return rc < 0 ? -1 : 0;
}

static void publish_device(void)
{
    if (!g_dev_ok) return;
    char path[512], block[1024], node[64], extra[64];
    device_info_block(&g_dev, block, sizeof block);
    int has_node = read_all(KTU_WALT_CAP_NODE, node, sizeof node) == 0;
    snprintf(extra, sizeof extra, "walt_cap_node=%s\n", has_node ? "yes" : "no");
    strncat(block, extra, sizeof block - strlen(block) - 1);
    snprintf(path, sizeof path, "%s/run", g_c.module_dir);
    mkdir_p(path);
    snprintf(path, sizeof path, "%s/run/device", g_c.module_dir);
    write_text(path, block);
}

static void log_device_compat(void)
{
    if (!g_dev_ok) return;
    char node[64], sum[512];
    int has_node = read_all(KTU_WALT_CAP_NODE, node, sizeof node) == 0;
    int walt_gov = 0;
    for (int i = 0; i < g_npol; i++) {
        char p[192], gov[32];
        snprintf(p, sizeof p, "%s/cpufreq/policy%d/scaling_governor", KTU_CPU_ROOT, g_pol[i].id);
        if (read_all(p, gov, sizeof gov) == 0) { trim_value(gov); if (!strcmp(gov, "walt")) walt_gov = 1; }
    }
    device_info_summary(&g_dev, sum, sizeof sum);
    log_msg("设备识别 %s", sum);
    log_msg("适配结论 %s：%s（policies=%d governor_walt=%s）",
            g_dev.market[0] ? g_dev.market : (g_dev.model[0] ? g_dev.model : "未知机型"),
            has_node ? (walt_gov ? "WALT cap 可用，按 CPU 拓扑动态映射 cluster"
                                 : "有 WALT cap 节点，但当前 governor 非 walt，暂不写入")
                     : "无 WALT cap 节点，仅使用 scaling_max_freq",
            g_npol, walt_gov ? "yes" : "no");
}

static int publish_pid(void)
{
    char path[512], buf[128];
    unsigned long long start = proc_start(getpid());
    if (!start) { errno = EIO; return -1; }
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    snprintf(buf, sizeof buf, "%d %llu\n", (int)getpid(), start);
    return write_text(path, buf);
}

static void clear_pid(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    unlink(path);
}

static void publish_fg(const char *state)
{
    char path[512], buf[1024];
    const int live = !strcmp(state, "running");
    const int game = live && !strcmp(g_scene_name, "game");
    const char *fg = live ? g_fg : "";
    const char *mode = g_c.limit_mode == LIMIT_OFF ? "off" :
                       g_c.limit_mode == LIMIT_BASIC ? "basic" : "advanced";
    const char *status = game ? "game" : state;
    snprintf(path, sizeof path, "%s/state", g_c.module_dir);
    snprintf(buf, sizeof buf, "%s\n", live ? "running" : state);
    write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%s\t%s\t%s\n", *fg ? fg : "-",
             live && g_fg_src[0] ? g_fg_src : "-", game ? "game" : "normal");
    write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/app_fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%ld %s %d\n", (long)time(NULL), *fg ? fg : "-", !g_screen_on);
    write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/status", g_c.module_dir);
    snprintf(buf, sizeof buf,
             "state=%s\nfg=%s\nscene=%s\nengine=bin\ngame_pkg=%s\nscreen=%s\nsoc=%s\n"
             "last_seen=%lld\nlimit_mode=%s\nwalt_cap_enabled=%d\ngpu_result=%luMHz\n",
             status, fg, live ? g_scene_name : "", game ? fg : "",
             g_screen_on ? "on" : "off", g_dev.soc, now_ms(), mode, g_c.walt_cap_enabled,
             read_ul("/sys/class/kgsl/kgsl-3d0/gpuclk") / 1000000UL);
    write_text(path, buf);
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }
static void print_status(void)
{
    puts(running_daemon(NULL) ? "running" : "stopped");
}

static void apply_once(void)
{
    int sp = scene_pct();
    if (!strcmp(g_scene_name, "game") || !strcmp(g_scene_name, "blacklist")) {
        (void)apply_walt_cap(0);
        int owned = 0;
        for (int i = 0; i < g_npol; ++i) owned |= g_pol[i].owns_cap;
        if (owned) release_owned_caps();
        return;
    }
    char ctx[160]; current_context(ctx, sizeof ctx);
    for (int i = 0; i < g_npol; i++) {
        struct policy *p = &g_pol[i]; unsigned long cur = read_ul(p->max_path), mn = read_ul(p->min_path);
        if (!cur) continue;
        if (!p->baseline_max) p->baseline_max = cur;
        unsigned long target = p->limit;
        if (target > p->baseline_max) target = p->baseline_max;
        if (!p->last_observed_max) p->last_observed_max = cur;
        /* A changed sysfs value is an external decision, whether or not KTU owns a cap. */
        if (cur != p->last_observed_max && !(p->owns_cap && cur == p->owned_max)) {
            p->owns_cap = 0; p->owned_max = 0; p->baseline_max = cur; p->last_observed_max = cur;
            snprintf(p->yielded_context, sizeof p->yielded_context, "%s", ctx);
            save_cap_journal(); continue;
        }
        if (mn && target <= mn) {
            /* Do not lower max to min (which would pin the policy); let the system control both. */
            if (!g_c.dry_run && p->owns_cap && cur == p->owned_max && p->baseline_max >= mn && p->baseline_max > cur)
                (void)write_ul(p->max_path, p->baseline_max);
            p->owns_cap = 0; p->owned_max = 0; p->last_observed_max = read_ul(p->max_path);
            snprintf(p->yielded_context, sizeof p->yielded_context, "%s", ctx);
            save_cap_journal(); continue;
        }
        if (!p->owns_cap && p->yielded_context[0] && !strcmp(p->yielded_context, ctx)) continue;
        if (p->yielded_context[0] && strcmp(p->yielded_context, ctx)) p->yielded_context[0] = 0;
        if (cur == target) { p->last_observed_max = cur; continue; }
        if (cur < target && !p->owns_cap) { p->last_observed_max = cur; continue; }
        if (g_c.dry_run) { printf("dry-run policy%d scaling_max_freq %lu -> %lu scene=%s(%d%%)\n",p->id,cur,target,g_scene_name,sp);fflush(stdout);continue; }
        /* Persist intent before touching sysfs, so a crash between write and readback is recoverable. */
        p->owned_max = target;
        p->owns_cap = target != p->baseline_max;
        save_cap_journal();
        if (write_ul(p->max_path, target) == 0) {
            unsigned long actual = read_ul(p->max_path);
            if (!actual) { p->owns_cap = 0; p->owned_max = 0; save_cap_journal(); continue; }
            p->owns_cap = actual != p->baseline_max; p->owned_max = p->owns_cap ? actual : 0;
            p->last_observed_max = actual; p->writes++;
            log_msg("policy%d scaling_max_freq %lu -> %lu (fg=%s scene=%s; min/governor untouched)",p->id,cur,actual,g_fg[0]?g_fg:"-",g_scene_name);
            save_cap_journal();
        } else { p->owns_cap = 0; p->owned_max = 0; save_cap_journal(); }
    }
}

static void usage(void)
{
    printf("powerd - KTU core " VERSION "\n用法: powerd [--daemon|--stop|--restart|--status|--probe|--device|--once] [--config PATH] [--dry-run] [--set KEY=VALUE]...\n    --device  识别当前机型并输出 KEY=VALUE（不启动守护）\n");
}

int main(int argc, char **argv)
{
    const char *mode="--daemon", *config=NULL; int once=0;
    memset(&g_c,0,sizeof g_c);
    g_c.interval_sec=3;g_c.pct_big=44;g_c.pct_mid2=50;g_c.pct_mid=48;g_c.pct_little=60;g_c.scene_enabled=0;
    g_scene.static_pct=100;g_scene.camera_pct=80;g_scene.nav_pct=65;g_scene.reading_pct=45;g_scene.social_pct=55;g_scene.music_pct=40;g_scene.media_pct=60;g_scene.interactive_pct=75;
    snprintf(g_c.log_level,sizeof g_c.log_level,"info");
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"--daemon")||!strcmp(argv[i],"start"))mode="--daemon";
        else if(!strcmp(argv[i],"--stop")||!strcmp(argv[i],"stop"))mode="--stop";
        else if(!strcmp(argv[i],"--status")||!strcmp(argv[i],"status"))mode="--status";
        else if(!strcmp(argv[i],"--probe")||!strcmp(argv[i],"probe"))mode="--probe";
        else if(!strcmp(argv[i],"--device")||!strcmp(argv[i],"device"))mode="--device";
        else if(!strcmp(argv[i],"--restart")||!strcmp(argv[i],"restart"))mode="--restart";
        else if(!strcmp(argv[i],"--config")&&i+1<argc)config=argv[++i];
        else if(!strcmp(argv[i],"--dry-run"))g_c.dry_run=1;
        else if(!strcmp(argv[i],"--once"))once=1;
        else if((!strcmp(argv[i],"--games")||!strcmp(argv[i],"--log-level"))&&i+1<argc)i++;
        else if(!strcmp(argv[i],"--set")&&i+1<argc){char *kv=argv[++i],*eq=strchr(kv,'=');if(eq){*eq=0;const char*v=eq+1;
            if(!strcmp(kv,"INTERVAL"))g_c.interval_sec=atoi(v);else if(!strcmp(kv,"CPU_PCT_BIG"))g_c.pct_big=atoi(v);else if(!strcmp(kv,"CPU_PCT_MID2"))g_c.pct_mid2=atoi(v);else if(!strcmp(kv,"CPU_PCT_MID"))g_c.pct_mid=atoi(v);else if(!strcmp(kv,"CPU_PCT_LITTLE"))g_c.pct_little=atoi(v);else if(!strcmp(kv,"SCENE_ENABLED"))g_c.scene_enabled=atoi(v);}}
        else if(!strcmp(argv[i],"-h")||!strcmp(argv[i],"--help")){usage();return 0;}
        else if(!strcmp(argv[i],"-V")||!strcmp(argv[i],"--version")){puts(VERSION);return 0;}
    }
    if (!strcmp(mode, "--device")) {
        struct device_info di;
        if (device_info_read("", getenv("KTU_NO_GETPROP") ? 0 : 1, &di)) {
            puts("device=unknown"); return 1;
        }
        char block[1024];
        device_info_block(&di, block, sizeof block);
        fputs(block, stdout);
        return 0;
    }
    ssize_t en = readlink("/proc/self/exe", g_exe, sizeof g_exe - 1);
    if (en <= 0 || (size_t)en >= sizeof g_exe - 1) return 1;
    g_exe[en] = '\0';
    char exe_dir[sizeof g_exe];
    memcpy(exe_dir, g_exe, (size_t)en + 1);
    char *slash = strrchr(exe_dir, '/');
    if (!slash) return 1;
    *slash = '\0';
    if ((slash = strrchr(exe_dir, '/')) && !strcmp(slash, "/bin")) *slash = '\0';
    if (snprintf(g_c.module_dir, sizeof g_c.module_dir, "%s", *exe_dir ? exe_dir : "/") >= (int)sizeof g_c.module_dir ||
        (config ? snprintf(g_c.config, sizeof g_c.config, "%s", config) :
                  snprintf(g_c.config, sizeof g_c.config, "%s/powerd.conf", g_c.module_dir)) >= (int)sizeof g_c.config) {
        log_msg("模块或配置路径过长"); return 1;
    }
    if (!strcmp(mode, "--status")) { print_status(); return 0; }
    if (!strcmp(mode, "--probe")) {
        struct daemon_ref ref;
        if (!running_daemon(&ref)) return 1;
        printf("%d\n", (int)ref.pid);
        return 0;
    }
    int stop_request = !strcmp(mode, "--stop");
    int replace = stop_request || !strcmp(mode, "--restart");
    signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGPIPE, SIG_IGN);
    if (take_daemon_lock(replace) != 0) { log_msg("无法获取守护进程锁：%s", strerror(errno)); return 1; }
    clear_pid();
    char run[512];
    snprintf(run, sizeof run, "%s/run", g_c.module_dir); mkdir_p(run);
    if (!once && !stop_request) {
        snprintf(g_log_path, sizeof g_log_path, "%s/powerd.log", g_c.module_dir);
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd >= 0) { if (fd != STDERR_FILENO) { dup2(fd, STDERR_FILENO); close(fd); } }
    }
    g_dev_ok = device_info_read("", getenv("KTU_NO_GETPROP") ? 0 : 1, &g_dev) == 0;
    load_conf(g_c.config, &g_c);
    discover();
    { struct stat cs; if (stat(g_c.config, &cs) == 0) g_config_stamp = config_stamp(&cs); }
    snprintf(g_cap_journal_path, sizeof g_cap_journal_path, "%s/powerd.cap-ledger", g_c.module_dir);
    snprintf(g_games_path, sizeof g_games_path, "%s/games.txt", g_c.module_dir);
    load_games_file(); load_cap_journal();
    g_screen_on = screen_is_on();
    detect_foreground(); compute_limits(); init_walt_cap();
    int rc = 0;
    if (stop_request || g_c.limit_mode == LIMIT_OFF || g_stop) goto stopped;
    if (!g_npol) { log_msg("未找到 cpufreq policy"); rc = 1; goto stopped; }
    log_device_compat();
    publish_device();
    if (once) {
        apply_once(); apply_walt_cap(1); publish_fg("running");
        daemon_unlock(); return 0;
    }
    if (publish_pid() != 0) { log_msg("无法发布守护 PID：%s", strerror(errno)); rc = 1; goto stopped; }
    log_msg("守护已启动 policies=%d interval=%ds fg=%s(%s) scene=%s", g_npol, g_c.interval_sec,
            *g_fg ? g_fg : "-", *g_fg_src ? g_fg_src : "-", g_scene_name);
    long long next_check = 0;
    while (!g_stop) {
        struct stat st;
        if (stat(g_c.config, &st) == 0 && config_stamp(&st) != g_config_stamp) {
            g_config_stamp = config_stamp(&st);
            load_conf(g_c.config, &g_c);
            ++g_config_generation;
        }
        if (g_c.limit_mode == LIMIT_OFF || g_stop) break;
        g_screen_on = screen_is_on(); load_games_file(); detect_foreground();
        if (strcmp(g_fg, g_fg_prev)) {
            log_msg("前台 %s -> %s (%s)", *g_fg_prev ? g_fg_prev : "-", *g_fg ? g_fg : "-",
                    *g_fg_src ? g_fg_src : "-");
            snprintf(g_fg_prev, sizeof g_fg_prev, "%s", g_fg);
        }
        compute_limits();
        int game = !strcmp(g_scene_name, "game");
        if (game != g_is_game) log_msg("场景切换 %s -> %s (fg=%s)",
                                       g_is_game ? "game" : "daily", game ? "game" : "daily", g_fg);
        g_is_game = game;
        apply_once(); apply_walt_cap(1); publish_fg("running");
        long long now = now_ms();
        if (now >= next_check) {
            next_check = now + 5000;
            if (*g_log_path && stat(g_log_path, &st) == 0 && st.st_size > 512 * 1024) {
                int fd = open(g_log_path, O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW);
                if (fd >= 0) { close(fd); log_msg("日志超过0.5MB，已截断"); }
            }
        }
        int seconds = g_c.interval_sec < 1 ? 1 : g_c.interval_sec > 60 ? 60 : g_c.interval_sec;
        /* A termination signal interrupts this wait. */
        struct timespec delay = { .tv_sec = seconds };
        while (!g_stop && nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
    }
stopped:
    if (apply_walt_cap(0) != 0) rc = 1;
    if (release_owned_caps() != 0) rc = 1;
    publish_fg("stopped"); clear_pid();
    daemon_unlock();
    if (stop_request && rc == 0) puts("stopped");
    return rc;
}
