// SPDX-License-Identifier: GPL-2.0
// KTU: drop-in powerd core for powerd_freqcap.
// Foreground semantics follow Kin; CPU control is a relinquishable max ceiling only.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <dirent.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <stdarg.h>

#define MAX_POL 8
#define MAX_PROFILE_RULES 256
#define VERSION "ktu-1.3.0"
#define FG_TTL_SEC 15

struct conf {
    int interval_sec;
    int pct_big, pct_mid2, pct_mid, pct_little;
    int dry_run;
    char config[256];
    char module_dir[256];
    char log_level[16];
    char fg_ignore_pkgs[2048];
    int scene_enabled;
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

struct profile_rule {
    char pattern[256];
    char mode[64];
};

static struct conf g_c;
static struct policy g_pol[MAX_POL];
static int g_npol;
static volatile sig_atomic_t g_stop;

static char g_fg[128];
static char g_fg_src[32];
static char g_fg_kind[32];
static char g_fg_prev[128];
static time_t g_fg_at;
static time_t g_fg_ok_at;
static char g_games[4096];
static char g_games_path[512];
static time_t g_games_mtime;
static struct profile_rule g_profiles[MAX_PROFILE_RULES];
static int g_profile_count;
static char g_profile_path[512];
static time_t g_profile_mtime;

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
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, (size_t)len);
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

static void write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    (void)write(fd, text, strlen(text));
    close(fd);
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

static void load_profile_file(void)
{
    static const char *paths[] = {
        "/sdcard/Android/Kin/AI/perapp_powermode.txt",
        "/storage/emulated/0/Android/Kin/AI/perapp_powermode.txt",
        "/sdcard/Android/Kin/perapp_powermode.txt",
        "/storage/emulated/0/Android/Kin/perapp_powermode.txt",
    };
    const char *chosen = NULL; struct stat st;
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (stat(paths[i], &st) == 0 && S_ISREG(st.st_mode)) { chosen = paths[i]; break; }
    }
    if (!chosen) { if (g_profile_count || g_profile_path[0]) g_config_generation++; g_profile_count = 0; g_profile_path[0] = 0; g_profile_mtime = 0; return; }
    if (!strcmp(g_profile_path, chosen) && st.st_mtime == g_profile_mtime) return;
    snprintf(g_profile_path, sizeof g_profile_path, "%s", chosen);
    FILE *f = fopen(chosen, "r"); if (!f) return;
    g_profile_count = 0;
    char line[640];
    while (g_profile_count < MAX_PROFILE_RULES && fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#'); if (hash) *hash = 0;
        trim_value(line);
        char pattern[256], mode[64];
        if (!line[0] || sscanf(line, "%255s %63s", pattern, mode) != 2 || !strcmp(pattern, "*")) continue;
        snprintf(g_profiles[g_profile_count].pattern, sizeof g_profiles[0].pattern, "%s", pattern);
        snprintf(g_profiles[g_profile_count].mode, sizeof g_profiles[0].mode, "%s", mode);
        g_profile_count++;
    }
    fclose(f);
    g_profile_mtime = st.st_mtime;
    g_config_generation++;
}

static const char *profile_scene(const char *pkg)
{
    for (int i = 0; i < g_profile_count; i++) {
        if (!match_pattern(g_profiles[i].pattern, pkg)) continue;
        const char *m = g_profiles[i].mode;
        if (!strncmp(m, "game_", 5) || !strcmp(m, "game")) return "game";
        if (!strcmp(m, "video")) return "media";
        if (!strcmp(m, "music")) return "music";
        if (!strcmp(m, "social")) return "social";
        if (!strcmp(m, "reading")) return "reading";
    }
    return "";
}

static void discover(void)
{
    g_npol = 0;
    for (int id = 0; id < 32 && g_npol < MAX_POL; id++) {
        char dir[128], path[160], buf[2048];
        snprintf(dir, sizeof dir, "/sys/devices/system/cpu/cpufreq/policy%d", id);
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
        "com.ktwo.kin", "com.ktwo.cts", "com.oplus.games", "com.coloros.gamespace*",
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
    /* Kin: cgroup.procs wins; tasks is only the missing/empty-node fallback. */
    int r = scan_cgroup("/dev/cpuset/top-app/cgroup.procs", out, n);
    if (r == -1) r = scan_cgroup("/dev/cpuset/top-app/tasks", out, n);
    return r;
}

static void detect_foreground(void)
{
    char buf[256];
    static const char *paths[] = {
        "/sdcard/Android/Kin/topapp.txt", "/storage/emulated/0/Android/Kin/topapp.txt",
        "/sdcard/Android/FreqCap/topapp.txt", "/storage/emulated/0/Android/FreqCap/topapp.txt",
    };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        if (read_fresh_push(paths[i], buf, sizeof buf) == 0) {
            snprintf(g_fg, sizeof g_fg, "%s", buf);
            snprintf(g_fg_src, sizeof g_fg_src, "%s", i < 2 ? "kin_accessibility" : "freqcap_accessibility");
            g_fg_at = g_fg_ok_at = time(NULL);
            snprintf(g_fg_kind, sizeof g_fg_kind, "%s", foreground_blacklisted(buf) ? "blacklist" :
                     ((list_contains(g_games, buf) || !strcmp(profile_scene(buf), "game")) ? "game" : "app"));
            return;
        }
    }
    if (read_top_app(buf, sizeof buf) == 0) {
        snprintf(g_fg, sizeof g_fg, "%s", buf);
        snprintf(g_fg_src, sizeof g_fg_src, "top_app_cpuset");
        g_fg_at = g_fg_ok_at = time(NULL);
        snprintf(g_fg_kind, sizeof g_fg_kind, "%s", foreground_blacklisted(buf) ? "blacklist" :
                 ((list_contains(g_games, buf) || !strcmp(profile_scene(buf), "game")) ? "game" : "app"));
        return;
    }
    g_fg[0] = g_fg_src[0] = g_fg_kind[0] = 0;
    g_fg_at = 0;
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
    /* Kin game and blacklisted apps release all KTU ceilings even when scene mode is off. */
    if (pkg[0] && foreground_blacklisted(pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "blacklist"); return 100; }
    const char *profile = pkg[0] ? profile_scene(pkg) : "";
    if ((pkg[0] && !strcmp(profile, "game")) || (pkg[0] && in_game_list(pkg))) { snprintf(g_scene_name, sizeof g_scene_name, "game"); return 100; }
    if (!g_c.scene_enabled) return 100;
    if (!g_screen_on) { snprintf(g_scene_name, sizeof g_scene_name, "static"); return g_scene.static_pct; }
    if (!pkg[0]) { snprintf(g_scene_name, sizeof g_scene_name, "unknown"); return g_scene.interactive_pct; }
    if (!strcmp(profile, "media") || pkg_in_list(g_scene.media_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "media"); return g_scene.media_pct; }
    if (!strcmp(profile, "music") || pkg_in_list(g_scene.music_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "music"); return g_scene.music_pct; }
    if (!strcmp(profile, "social") || pkg_in_list(g_scene.social_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "social"); return g_scene.social_pct; }
    if (!strcmp(profile, "reading") || pkg_in_list(g_scene.reading_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "reading"); return g_scene.reading_pct; }
    if (pkg_in_list(g_scene.nav_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "navigation"); return g_scene.nav_pct; }
    if (pkg_in_list(g_scene.camera_pkgs, pkg)) { snprintf(g_scene_name, sizeof g_scene_name, "camera"); return g_scene.camera_pct; }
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
    if (!g_cap_journal_path[0]) return;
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

static void release_owned_caps(void)
{
    for (int i = 0; i < g_npol; i++) {
        struct policy *p = &g_pol[i];
        if (!p->owns_cap || !p->owned_max) continue;
        unsigned long cur = read_ul(p->max_path), mn = read_ul(p->min_path);
        if (cur == p->owned_max && p->baseline_max > cur && (!mn || p->baseline_max >= mn)) {
            if (write_ul(p->max_path, p->baseline_max) == 0)
                log_msg("policy%d stop restore scaling_max_freq %lu -> %lu", p->id, cur, p->baseline_max);
        }
        p->owns_cap = 0; p->owned_max = 0;
    }
    save_cap_journal();
}

static void current_context(char *out, size_t n)
{
    snprintf(out, n, "%s|%s|%u", g_fg[0] ? g_fg : "-", g_scene_name, g_config_generation);
}

static void publish_state(const char *text)
{
    char path[512]; snprintf(path, sizeof path, "%s/state", g_c.module_dir); write_text(path, text);
    if (strcmp(text, "running")) { snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir); unlink(path); return; }
    snprintf(path, sizeof path, "%s/powerd.lock", g_c.module_dir); mkdir_p(path);
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    char proc[64], buf[2048]; unsigned long long start = 0;
    snprintf(proc, sizeof proc, "/proc/%d/stat", (int)getpid());
    if (read_all(proc, buf, sizeof buf) == 0) {
        int field = 0; char *p = buf;
        while (*p && field < 21) { while (*p && *p != ' ') p++; while (*p == ' ') p++; field++; }
        start = strtoull(p, NULL, 10);
    }
    snprintf(buf, sizeof buf, "%d %llu\n", (int)getpid(), start); write_text(path, buf);
}

static void publish_fg(void)
{
    char path[512], buf[512];
    snprintf(path, sizeof path, "%s/run/fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%s\t%s\t%s\n", g_fg[0] ? g_fg : "-", g_fg_src[0] ? g_fg_src : "-", g_is_game ? "game" : "normal"); write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/app_fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%ld %s 0\n", (long)time(NULL), g_fg[0] ? g_fg : "-"); write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/status", g_c.module_dir);
    snprintf(buf, sizeof buf, "state=running\nfg=%s\nscene=%s\nengine=bin\ngpu_result=%luMHz\n",
             g_fg[0] ? g_fg : "", g_is_game ? "game" : g_scene_name,
             read_ul("/sys/class/kgsl/kgsl-3d0/gpuclk") / 1000000UL);
    write_text(path, buf);
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }
static void print_status(void) { char p[512], b[128]; snprintf(p,sizeof p,"%s/state",g_c.module_dir); if(read_all(p,b,sizeof b)) puts("unknown"); else printf("%s",b); }
static void print_probe(void) { char p[512],b[128];snprintf(p,sizeof p,"%s/powerd.lock/pid",g_c.module_dir);if(read_all(p,b,sizeof b))exit(1);int id=atoi(b);if(id<=0||kill(id,0))exit(1);exit(0); }

static void apply_once(void)
{
    int sp = scene_pct(); char ctx[160]; current_context(ctx, sizeof ctx);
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
        if (mn && target < mn) {
            /* Do not lower max to min (which would pin the policy); let the system control both. */
            if (p->owns_cap && cur == p->owned_max && p->baseline_max >= mn && p->baseline_max > cur)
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
    printf("powerd - KTU core " VERSION "\n用法: powerd [--daemon|--stop|--status|--probe|--once] [--config PATH] [--dry-run] [--set KEY=VALUE]...\n");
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
    char exe[512];ssize_t en=readlink("/proc/self/exe",exe,sizeof exe-1);
    if(en>0){exe[en]=0;char *slash=strrchr(exe,'/');if(slash){*slash=0;char *s2=strrchr(exe,'/');if(s2)snprintf(g_c.module_dir,sizeof g_c.module_dir,"%.*s",(int)(s2-exe),exe);}}
    if(!g_c.module_dir[0])snprintf(g_c.module_dir,sizeof g_c.module_dir,"/data/adb/modules/powerd_freqcap");
    if(config)snprintf(g_c.config,sizeof g_c.config,"%s",config);else snprintf(g_c.config,sizeof g_c.config,"%s/powerd.conf",g_c.module_dir);
    if(!strcmp(mode,"--status")){print_status();return 0;}if(!strcmp(mode,"--probe")){print_probe();return 0;}
    if(!strcmp(mode,"--stop")){char p[512],b[128];snprintf(p,sizeof p,"%s/powerd.lock/pid",g_c.module_dir);if(!read_all(p,b,sizeof b)){int pid=atoi(b);if(pid>0)kill(pid,SIGTERM);}puts("stopped");return 0;}
    if(!once){snprintf(g_log_path,sizeof g_log_path,"%s/powerd.log",g_c.module_dir);int fd=open(g_log_path,O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd>=0){dup2(fd,STDERR_FILENO);close(fd);}}
    load_conf(g_c.config,&g_c);discover();if(!g_npol){log_msg("未找到 cpufreq policy");return 1;}
    { struct stat cs; if(stat(g_c.config,&cs)==0) g_config_stamp=(long long)cs.st_mtime; }
    snprintf(g_cap_journal_path,sizeof g_cap_journal_path,"%s/powerd.cap-ledger",g_c.module_dir);
    snprintf(g_games_path,sizeof g_games_path,"%s/games.txt",g_c.module_dir);
    load_games_file();load_profile_file();load_cap_journal();g_screen_on=screen_is_on();
    int ifd=inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
    if(ifd>=0){inotify_add_watch(ifd,"/sdcard/Android/FreqCap",IN_MODIFY|IN_CLOSE_WRITE|IN_CREATE);inotify_add_watch(ifd,"/sdcard/Android/Kin",IN_MODIFY|IN_CLOSE_WRITE|IN_MOVED_TO);inotify_add_watch(ifd,"/dev/cpuset/top-app/cgroup.procs",IN_MODIFY);}
    detect_foreground();g_is_game=in_game_list(g_fg)||!strcmp(profile_scene(g_fg),"game");compute_limits();
    if(once){apply_once();publish_fg();if(ifd>=0)close(ifd);return 0;}
    signal(SIGINT,on_signal);signal(SIGTERM,on_signal);signal(SIGPIPE,SIG_IGN);
    publish_state("running");publish_fg();log_msg("守护已启动 policies=%d interval=%ds fg=%s(%s) scene=%s",g_npol,g_c.interval_sec,g_fg[0]?g_fg:"-",g_fg_src[0]?g_fg_src:"-",g_scene_name);
    for(int i=0;i<g_npol;i++)log_msg(" policy%d max=%lu limit=%lu",g_pol[i].id,g_pol[i].avail_max,g_pol[i].limit);
    long long next_check=0;
    while(!g_stop){if(ifd>=0){char ev[4096];while(read(ifd,ev,sizeof ev)>0){}}
        g_screen_on=screen_is_on();load_games_file();load_profile_file();detect_foreground();
        if(strcmp(g_fg,g_fg_prev)){log_msg("前台 %s -> %s (%s)",g_fg_prev[0]?g_fg_prev:"-",g_fg[0]?g_fg:"-",g_fg_src[0]?g_fg_src:"-");snprintf(g_fg_prev,sizeof g_fg_prev,"%s",g_fg);}
        int was=g_is_game;g_is_game=in_game_list(g_fg)||!strcmp(profile_scene(g_fg),"game");if(was!=g_is_game)log_msg("场景切换 %s -> %s (fg=%s)",was?"game":"daily",g_is_game?"game":"daily",g_fg);
        compute_limits();apply_once();publish_fg();
        int delay=g_c.interval_sec*1000;if(delay<100)delay=100;usleep((useconds_t)delay*1000);
        long long t=now_ms();if(t>=next_check){next_check=t+5000;
            if(g_log_path[0]){struct stat st;if(stat(g_log_path,&st)==0&&st.st_size>512*1024){int fd=open(g_log_path,O_WRONLY|O_TRUNC|O_CLOEXEC);if(fd>=0)close(fd);log_msg("日志超过0.5MB，已截断");}}
            struct stat st;if(stat(g_c.config,&st)==0){long long stamp=(long long)st.st_mtime;if(stamp!=g_config_stamp){g_config_stamp=stamp;load_conf(g_c.config,&g_c);g_config_generation++;compute_limits();}}
        }
    }
    release_owned_caps();publish_state("stopped");log_msg("守护已停止");if(ifd>=0)close(ifd);return 0;
}
