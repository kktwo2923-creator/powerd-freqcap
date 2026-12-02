// SPDX-License-Identifier: GPL-2.0
// ktuned-powerd: drop-in replacement for freqcap's powerd.
// Enforces scaling_max_freq ceilings + foreground detection
// (accessibility push first, top-app cgroup fallback, inotify notify-only).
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
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <stdarg.h>

#define MAX_POL 8
#define VERSION "ktu-1.2.0"
#define FG_TTL_SEC 15

struct conf {
    int interval_sec;
    int pct_big, pct_mid2, pct_mid, pct_little;
    int dry_run;
    char config[256];
    char module_dir[256];
    char log_level[16];
    /* scene */
    int scene_enabled;
    int scene_game_pct;
    int scene_min_dwell;
};

struct policy {
    int id;
    char max_path[160];
    unsigned long avail_max;
    unsigned long avail[64];
    int navail;
    unsigned long limit;
    unsigned long writes;
};

static struct conf g_c;
static struct policy g_pol[MAX_POL];
static int g_npol;
static volatile sig_atomic_t g_stop;

/* foreground */
static char g_fg[128];
static char g_fg_src[32];
static time_t g_fg_at;
static char g_games[4096];

static struct {
    int enabled;
    int static_pct, camera_pct, nav_pct, reading_pct, social_pct, music_pct, media_pct, interactive_pct;
    int min_dwell_sec, big_offset;
    char camera_pkgs[2048], nav_pkgs[2048], reading_pkgs[2048];
    char social_pkgs[2048], music_pkgs[2048], media_pkgs[2048];
} g_scene;
static int g_is_game;
static time_t g_fg_ok_at;
static char g_log_path[512];
static char g_fg_prev[128];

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
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, buf, n - 1);
    close(fd);
    if (r < 0)
        return -1;
    buf[r] = 0;
    return 0;
}

static unsigned long read_ul(const char *path)
{
    char buf[64];
    if (read_all(path, buf, sizeof buf) != 0)
        return 0;
    return strtoul(buf, NULL, 10);
}

static int write_ul(const char *path, unsigned long v)
{
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%lu\n", v);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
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
    ssize_t w = write(fd, text, strlen(text));
    (void)w;
    close(fd);
}

static void trim_value(char *v)
{
    while (*v == ' ' || *v == '\t') memmove(v, v + 1, strlen(v));
    size_t n = strlen(v);
    while (n && (v[n-1]=='\n'||v[n-1]=='\r'||v[n-1]==' '||v[n-1]=='\t')) v[--n]=0;
    if (n >= 2 && ((v[0]=='"'&&v[n-1]=='"')||(v[0]=='\''&&v[n-1]=='\''))) {
        memmove(v, v+1, n-2); v[n-2]=0;
    }
}

static void load_conf(const char *path, struct conf *c)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        char *hash = strchr(v, '#');
        if (hash && hash != v && hash[-1] != '"' && hash[-1] != '\'') *hash = 0;
        trim_value(k);
        trim_value(v);
        if (!strcmp(k, "INTERVAL")) c->interval_sec = atoi(v);
        else if (!strcmp(k, "CPU_PCT_BIG")) c->pct_big = atoi(v);
        else if (!strcmp(k, "CPU_PCT_MID2")) c->pct_mid2 = atoi(v);
        else if (!strcmp(k, "CPU_PCT_MID")) c->pct_mid = atoi(v);
        else if (!strcmp(k, "CPU_PCT_LITTLE")) c->pct_little = atoi(v);
        else if (!strcmp(k, "SCENE_ENABLED")) c->scene_enabled = atoi(v);
        else if (!strcmp(k, "SCENE_GAME_PCT")) c->scene_game_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MIN_DWELL")) c->scene_min_dwell = atoi(v);
        else if (!strcmp(k, "SCENE_STATIC_PCT")) g_scene.static_pct = atoi(v);
        else if (!strcmp(k, "SCENE_CAMERA_PCT")) g_scene.camera_pct = atoi(v);
        else if (!strcmp(k, "SCENE_NAV_PCT")) g_scene.nav_pct = atoi(v);
        else if (!strcmp(k, "SCENE_READING_PCT")) g_scene.reading_pct = atoi(v);
        else if (!strcmp(k, "SCENE_SOCIAL_PCT")) g_scene.social_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MUSIC_PCT")) g_scene.music_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MEDIA_PCT")) g_scene.media_pct = atoi(v);
        else if (!strcmp(k, "SCENE_INTERACTIVE_PCT")) g_scene.interactive_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MIN_DWELL_SEC")) g_scene.min_dwell_sec = atoi(v);
        else if (!strcmp(k, "SCENE_BIG_OFFSET")) g_scene.big_offset = atoi(v);
        else if (!strcmp(k, "SCENE_CAMERA_PKGS")) snprintf(g_scene.camera_pkgs, sizeof g_scene.camera_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_NAV_PKGS")) snprintf(g_scene.nav_pkgs, sizeof g_scene.nav_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_READING_PKGS")) snprintf(g_scene.reading_pkgs, sizeof g_scene.reading_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_SOCIAL_PKGS")) snprintf(g_scene.social_pkgs, sizeof g_scene.social_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_MUSIC_PKGS")) snprintf(g_scene.music_pkgs, sizeof g_scene.music_pkgs, "%s", v);
        else if (!strcmp(k, "SCENE_MEDIA_PKGS")) snprintf(g_scene.media_pkgs, sizeof g_scene.media_pkgs, "%s", v);
        else if (!strcmp(k, "GAMES")) snprintf(g_games, sizeof g_games, "%s", v);
        else if (!strcmp(k, "LOG_LEVEL")) snprintf(c->log_level, sizeof c->log_level, "%s", v);
    }
    fclose(f);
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
        snprintf(path, sizeof path, "%s/scaling_available_frequencies", dir);
        if (read_all(path, buf, sizeof buf) == 0) {
            char *save = NULL;
            for (char *t = strtok_r(buf, " \n\t", &save); t; t = strtok_r(NULL, " \n\t", &save)) {
                unsigned long v = strtoul(t, NULL, 10);
                if (v > p->avail_max) p->avail_max = v;
                if (p->navail < 64) p->avail[p->navail++] = v;
            }
            for (int a = 0; a < p->navail; a++)
                for (int b = a + 1; b < p->navail; b++)
                    if (p->avail[b] < p->avail[a]) {
                        unsigned long tmp = p->avail[a];
                        p->avail[a] = p->avail[b];
                        p->avail[b] = tmp;
                    }
        }
        if (p->avail_max == 0) {
            snprintf(path, sizeof path, "%s/cpuinfo_max_freq", dir);
            p->avail_max = read_ul(path);
        }
        if (p->avail_max == 0) continue;
        g_npol++;
    }
}

/* ---------------------------------------------------------------- fg */

static int is_noise(const char *p)
{
    static const char *k[] = {
        "systemui", "inputmethod", "ttsengine", "launcher",
        "surfaceflinger", "system_server", "providers", "android.process",
        "ttsaccessibility", "accessibilityengine", "assistantscreen",
    };
    if (!p || !*p) return 1;
    if (p[0] == '[' || strchr(p, '/')) return 1;
    if (!strchr(p, '.')) return 1;   /* Android 包名至少两段 */
    for (size_t i = 0; i < sizeof(k)/sizeof(k[0]); i++)
        if (strstr(p, k[i])) return 1;
    return 0;
}

static int read_fresh_push(const char *path, char *out, size_t n)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (time(NULL) - st.st_mtime > FG_TTL_SEC) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(out, (int)n, f)) { fclose(f); return -1; }
    fclose(f);
    char *nl = strchr(out, '\n');
    if (nl) *nl = 0;
    trim_value(out);
    if (is_noise(out)) return -1;
    return 0;
}

static int read_top_app(char *out, size_t n)
{
    char buf[4096];
    if (read_all("/dev/cpuset/top-app/cgroup.procs", buf, sizeof buf) != 0)
        return -1;

    char found[256] = {0};
    int distinct = 0;
    char *save = NULL;
    for (char *t = strtok_r(buf, "\n", &save); t; t = strtok_r(NULL, "\n", &save)) {
        char path[64], cmd[256];
        snprintf(path, sizeof path, "/proc/%s/cmdline", t);
        if (read_all(path, cmd, sizeof cmd) != 0)
            continue;
        char *z = strchr(cmd, '\0');
        if (z) *z = 0;
        char *colon = strchr(cmd, ':');
        if (colon) *colon = 0;
        if (is_noise(cmd))
            continue;
        if (!found[0]) {
            snprintf(found, sizeof found, "%s", cmd);
            distinct = 1;
        } else if (strcmp(found, cmd) != 0) {
            distinct++;
        }
    }
    /* Kin 语义：cgroup 里只剩一个包才采纳，候选不明确就报未知 */
    if (distinct == 1) {
        snprintf(out, n, "%s", found);
        return 0;
    }
    return -1;
}

static void detect_foreground(void)
{
    char buf[128];

    if (read_fresh_push("/sdcard/Android/FreqCap/topapp.txt", buf, sizeof buf) == 0 ||
        read_fresh_push("/storage/emulated/0/Android/FreqCap/topapp.txt", buf, sizeof buf) == 0) {
        if (strcmp(g_fg, buf) || strcmp(g_fg_src, "a11y_freqcap")) {
            snprintf(g_fg, sizeof g_fg, "%s", buf);
            snprintf(g_fg_src, sizeof g_fg_src, "a11y_freqcap");
        }
        g_fg_at = time(NULL);
        g_fg_ok_at = g_fg_at;
        return;
    }
    if (read_top_app(buf, sizeof buf) == 0) {
        if (strcmp(g_fg, buf) || strcmp(g_fg_src, "cpuset")) {
            snprintf(g_fg, sizeof g_fg, "%s", buf);
            snprintf(g_fg_src, sizeof g_fg_src, "cpuset");
        }
        g_fg_at = time(NULL);
        g_fg_ok_at = g_fg_at;
    }
    /* 检测失败：不更新 g_fg_ok_at，由主循环按超时撤销场景 */
}

static int in_game_list(const char *pkg)
{
    if (!pkg || !*pkg || !g_games[0]) return 0;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", g_games);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ",; ", &save); t; t = strtok_r(NULL, ",; ", &save))
        if (!strcmp(t, pkg)) return 1;
    return 0;
}


/* ---------------------------------------------------------------- scene */

static int pkg_in_list(const char *list, const char *pkg)
{
    if (!list || !*list || !pkg || !*pkg)
        return 0;
    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ",; ", &save); t; t = strtok_r(NULL, ",; ", &save))
        if (!strcmp(t, pkg))
            return 1;
    return 0;
}

static int scene_pct(void)
{
    if (!g_c.scene_enabled)
        return 100;
    if (!g_fg[0])
        return g_scene.interactive_pct;
    const char *p = g_fg;
    if (pkg_in_list(g_scene.media_pkgs, p))   return g_scene.media_pct;
    if (pkg_in_list(g_scene.music_pkgs, p))   return g_scene.music_pct;
    if (pkg_in_list(g_scene.social_pkgs, p))  return g_scene.social_pct;
    if (pkg_in_list(g_scene.reading_pkgs, p)) return g_scene.reading_pct;
    if (pkg_in_list(g_scene.nav_pkgs, p))     return g_scene.nav_pct;
    if (pkg_in_list(g_scene.camera_pkgs, p))  return g_scene.camera_pct;
    if (pkg_in_list(g_games, p))              return 100;   /* 游戏不限制 */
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

static void compute_limits(void)
{
    int sp = scene_pct();
    for (int i = 0; i < g_npol; i++) {
        int pct = pct_for_index(i, g_npol) * sp / 100;
        if (pct <= 0 || pct > 100) pct = (pct <= 0 ? 1 : 100);
        unsigned long v = g_pol[i].avail_max * (unsigned long)pct / 100UL;
        unsigned long best = g_pol[i].navail ? g_pol[i].avail[0] : v;
        for (int a = 0; a < g_pol[i].navail; a++)
            if (g_pol[i].avail[a] <= v)
                best = g_pol[i].avail[a];
        g_pol[i].limit = best;
    }
}

static void publish_state(const char *text)
{
    char path[512];
    snprintf(path, sizeof path, "%s/state", g_c.module_dir);
    write_text(path, text);

    if (!strcmp(text, "running")) {
        char lock_dir[512], pid_path[512];
        snprintf(lock_dir, sizeof lock_dir, "%s/powerd.lock", g_c.module_dir);
        mkdir_p(lock_dir);
        snprintf(pid_path, sizeof pid_path, "%s/pid", lock_dir);
        unsigned long long starttime = 0;
        char stat_path[64], buf[2048];
        snprintf(stat_path, sizeof stat_path, "/proc/%d/stat", (int)getpid());
        if (read_all(stat_path, buf, sizeof buf) == 0) {
            int field = 0; char *p = buf;
            while (*p && field < 21) {
                while (*p && *p != ' ') p++;
                while (*p == ' ') p++;
                field++;
            }
            starttime = strtoull(p, NULL, 10);
        }
        char line[64];
        snprintf(line, sizeof line, "%d %llu\n", (int)getpid(), starttime);
        write_text(pid_path, line);
    } else {
        char pid_path[512];
        snprintf(pid_path, sizeof pid_path, "%s/powerd.lock/pid", g_c.module_dir);
        unlink(pid_path);
    }
}

static void publish_fg(void)
{
    char path[512], buf[512];
    mkdir_p(g_c.module_dir);
    snprintf(path, sizeof path, "%s/run/fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%s\t%s\t%s\n", g_fg[0] ? g_fg : "-",
             g_fg_src[0] ? g_fg_src : "-", g_is_game ? "game" : "normal");
    write_text(path, buf);

    /* App 的前台检测面板读 run/app_fg，格式：epoch pkg sleeping */
    snprintf(path, sizeof path, "%s/run/app_fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%ld %s %d\n", (long)time(NULL),
             g_fg[0] ? g_fg : "-", 0);
    write_text(path, buf);

    /* App 的 status 接口读 run/status 的 KEY=VALUE，必须带 fg */
    snprintf(path, sizeof path, "%s/run/status", g_c.module_dir);
    snprintf(buf, sizeof buf,
             "state=running\n"
             "fg=%s\n"
             "scene=%s\n"
             "engine=bin\n"
             "gpu_result=%luMHz\n",
             g_fg[0] ? g_fg : "",
             g_is_game ? "game" : "daily",
             read_ul("/sys/class/kgsl/kgsl-3d0/gpuclk") / 1000000UL);
    write_text(path, buf);
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }

static void print_status(void)
{
    char path[512], buf[128];
    snprintf(path, sizeof path, "%s/state", g_c.module_dir);
    if (read_all(path, buf, sizeof buf) != 0) { printf("unknown\n"); return; }
    printf("%s", buf);
}

static void print_probe(void)
{
    char path[512], buf[128];
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    if (read_all(path, buf, sizeof buf) != 0) exit(1);
    int pid = atoi(buf);
    if (pid <= 0 || kill(pid, 0) != 0) exit(1);
    exit(0);
}

static void apply_once(void)
{
    if (g_c.dry_run) {
        int sp = scene_pct();
        for (int i = 0; i < g_npol; i++) {
            printf("dry-run policy%d limit=%lu scene=%d%%\n", g_pol[i].id, g_pol[i].limit, sp);
        }
        fflush(stdout);
    }
    for (int i = 0; i < g_npol; i++) {
        struct policy *p = &g_pol[i];
        if (p->limit == 0) continue;
        unsigned long cur = read_ul(p->max_path);
        if (cur == 0) continue;
        if (cur > p->limit) {
            if (!g_c.dry_run && write_ul(p->max_path, p->limit) == 0) {
                p->writes++;
                log_msg("policy%d %lu -> %lu (fg=%s %s)", p->id, cur, p->limit, g_fg, g_is_game ? "game" : "daily");
            } else if (g_c.dry_run) {
                printf("dry-run policy%d %lu -> %lu\n", p->id, cur, p->limit); fflush(stdout);
            }
        }
    }
}

static void usage(void)
{
    printf("powerd - ktu core " VERSION "\n"
           "用法: powerd [--daemon|--stop|--status|--probe|--once] [--config PATH] [--dry-run] [--set KEY=VALUE]...\n");
}

int main(int argc, char **argv)
{
    const char *mode = "--daemon";
    const char *config = NULL;
    int once = 0;

    memset(&g_c, 0, sizeof g_c);
    g_c.interval_sec = 3;
    g_c.pct_big = 44;
    g_c.pct_mid2 = 50;
    g_c.pct_mid = 48;
    g_c.pct_little = 60;
    g_c.scene_enabled = 0;
    g_c.scene_game_pct = 100;
    g_c.scene_min_dwell = 3;
    g_scene.enabled = 0;
    g_scene.static_pct = 100;
    g_scene.camera_pct = 80;
    g_scene.nav_pct = 65;
    g_scene.reading_pct = 45;
    g_scene.social_pct = 55;
    g_scene.music_pct = 40;
    g_scene.media_pct = 60;
    g_scene.interactive_pct = 75;
    g_scene.min_dwell_sec = 4;
    g_scene.big_offset = 0;
    snprintf(g_c.log_level, sizeof g_c.log_level, "info");

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--daemon") || !strcmp(argv[i], "start")) mode = "--daemon";
        else if (!strcmp(argv[i], "--stop") || !strcmp(argv[i], "stop")) mode = "--stop";
        else if (!strcmp(argv[i], "--status") || !strcmp(argv[i], "status")) mode = "--status";
        else if (!strcmp(argv[i], "--probe") || !strcmp(argv[i], "probe")) mode = "--probe";
        else if (!strcmp(argv[i], "--restart") || !strcmp(argv[i], "restart")) mode = "--restart";
        else if (!strcmp(argv[i], "--config") && i + 1 < argc) config = argv[++i];
        else if (!strcmp(argv[i], "--dry-run")) g_c.dry_run = 1;
        else if (!strcmp(argv[i], "--once")) once = 1;
        else if (!strcmp(argv[i], "--games") || !strcmp(argv[i], "--log-level")) { if (i + 1 < argc) i++; }
        else if (!strcmp(argv[i], "--set") && i + 1 < argc) {
            char *kv = argv[++i];
            char *eq = strchr(kv, '=');
            if (eq) {
                *eq = 0; const char *v = eq + 1;
                if (!strcmp(kv, "INTERVAL")) g_c.interval_sec = atoi(v);
                else if (!strcmp(kv, "CPU_PCT_BIG")) g_c.pct_big = atoi(v);
                else if (!strcmp(kv, "CPU_PCT_MID2")) g_c.pct_mid2 = atoi(v);
                else if (!strcmp(kv, "CPU_PCT_MID")) g_c.pct_mid = atoi(v);
                else if (!strcmp(kv, "CPU_PCT_LITTLE")) g_c.pct_little = atoi(v);
                else if (!strcmp(kv, "SCENE_ENABLED")) g_c.scene_enabled = atoi(v);
                else if (!strcmp(kv, "SCENE_GAME_PCT")) g_c.scene_game_pct = atoi(v);
            }
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--version")) { printf("%s\n", VERSION); return 0; }
    }

    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        exe[n] = 0;
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = 0;
            char *slash2 = strrchr(exe, '/');
            if (slash2) snprintf(g_c.module_dir, sizeof g_c.module_dir, "%.*s", (int)(slash2 - exe), exe);
        }
    }
    if (g_c.module_dir[0] == 0)
        snprintf(g_c.module_dir, sizeof g_c.module_dir, "/data/adb/modules/powerd_freqcap");

    if (config) snprintf(g_c.config, sizeof g_c.config, "%s", config);
    else snprintf(g_c.config, sizeof g_c.config, "%s/powerd.conf", g_c.module_dir);

    if (!strcmp(mode, "--status")) { print_status(); return 0; }
    if (!strcmp(mode, "--probe")) { print_probe(); return 0; }
    if (!strcmp(mode, "--stop")) {
        char path[512], buf[128];
        snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
        if (read_all(path, buf, sizeof buf) == 0) {
            int pid = atoi(buf);
            if (pid > 0) kill(pid, SIGTERM);
        }
        printf("stopped\n");
        return 0;
    }

    /* daemon 模式才把 stderr 写进 powerd.log；--once 保持终端输出 */
    if (!once) {
        char logpath[512];
        snprintf(logpath, sizeof logpath, "%s/powerd.log", g_c.module_dir);
        snprintf(g_log_path, sizeof g_log_path, "%s", logpath);
        int logfd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDERR_FILENO);
            close(logfd);
        }
    }

    load_conf(g_c.config, &g_c);
    discover();
    if (g_npol == 0) { log_msg("未找到 cpufreq policy"); return 1; }

    /* foreground: inotify watch (notify only) */
    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd >= 0) {
        inotify_add_watch(ifd, "/sdcard/Android/FreqCap", IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE);
        inotify_add_watch(ifd, "/dev/cpuset/top-app/cgroup.procs", IN_MODIFY);
    }

    detect_foreground();
    g_is_game = in_game_list(g_fg);
    compute_limits();

    if (once) { apply_once(); publish_fg(); return 0; }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    publish_state("running");
    publish_fg();
    log_msg("守护已启动 policies=%d interval=%ds fg=%s(%s) scene=%s",
            g_npol, g_c.interval_sec, g_fg[0]?g_fg:"-", g_fg_src[0]?g_fg_src:"-", g_is_game?"game":"daily");
    for (int i = 0; i < g_npol; i++)
        log_msg("  policy%d max=%lu limit=%lu", g_pol[i].id, g_pol[i].avail_max, g_pol[i].limit);

    long long next_check = 0;
    while (!g_stop) {
        /* inotify 非阻塞读（只做通知），然后按 interval 轮询 */
        if (ifd >= 0) {
            char evbuf[4096];
            while (read(ifd, evbuf, sizeof evbuf) > 0) { }
        }

        detect_foreground();
        if (strcmp(g_fg, g_fg_prev) != 0) {
            log_msg("前台 %s -> %s (%s)", g_fg_prev[0] ? g_fg_prev : "-",
                    g_fg[0] ? g_fg : "-", g_fg_src[0] ? g_fg_src : "-");
            snprintf(g_fg_prev, sizeof g_fg_prev, "%s", g_fg);
        }

        /* 黑名单/未知不继承上一应用的场景：超过 3 秒检测不到就撤销 */
        if (g_is_game && time(NULL) - g_fg_ok_at > 3) {
            log_msg("前台超过3秒未更新，撤销场景");
            g_is_game = 0;
            g_fg[0] = 0;
            g_fg_src[0] = 0;
        }

        int was_game = g_is_game;
        g_is_game = in_game_list(g_fg);
        if (was_game != g_is_game) {
            log_msg("场景切换 %s -> %s (fg=%s)", was_game?"game":"daily", g_is_game?"game":"daily", g_fg);
        }
        compute_limits();
        apply_once();
        publish_fg();

        {
            int sleep_ms = g_c.interval_sec * 1000;
            if (sleep_ms < 100) sleep_ms = 100;
            usleep((useconds_t)sleep_ms * 1000);
        }

        long long t = now_ms();
        if (t >= next_check) {
            next_check = t + 5000;
            /* 日志超过 0.5MB 截断 */
            if (g_log_path[0]) {
                struct stat lst;
                if (stat(g_log_path, &lst) == 0 && lst.st_size > 512 * 1024) {
                    int fd = open(g_log_path, O_WRONLY | O_TRUNC | O_CLOEXEC);
                    if (fd >= 0) close(fd);
                    log_msg("日志超过 0.5MB，已截断");
                }
            }
            struct stat st;
            if (stat(g_c.config, &st) == 0) {
                static time_t last = 0;
                if (st.st_mtime != last) {
                    last = st.st_mtime;
                    load_conf(g_c.config, &g_c);
                    compute_limits();
                }
            }
        }
    }

    publish_state("stopped");
    log_msg("守护已停止");
    if (ifd >= 0) close(ifd);
    return 0;
}
