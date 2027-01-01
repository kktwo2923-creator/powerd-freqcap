// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <stdarg.h>

#include "walt_cap.h"
#include "gpu_cap.h"
#include "device_info.h"
#include "app_policy.h"
#include "game_presence.h"
#include "smart_policy.h"
#include "smart_sample.h"
#include "energy_plan.h"
#include "power_observe.h"
#include "version.h"

#define MAX_POL 8
#define VERSION KTU_BUILD
#define FG_PRIVATE_TTL_MS 5000
#define FG_LEGACY_TTL_MS 15000
#ifndef KTU_TOP_APP_PROCS
#define KTU_TOP_APP_PROCS "/dev/cpuset/top-app/cgroup.procs"
#endif
#ifndef KTU_TOP_APP_TASKS
#define KTU_TOP_APP_TASKS "/dev/cpuset/top-app/tasks"
#endif
#ifndef KTU_TOP_APP_PROC_ROOT
#define KTU_TOP_APP_PROC_ROOT "/proc"
#endif
#ifndef KTU_FG_APP
#define KTU_FG_APP "/data/user_de/0/com.ktwo.freqcap/files/topapp.txt"
#endif
#ifndef KTU_FG_PUSH
#define KTU_FG_PUSH "/sdcard/Android/FreqCap/topapp.txt"
#endif
#ifndef KTU_FG_PUSH_ALT
#define KTU_FG_PUSH_ALT "/storage/emulated/0/Android/FreqCap/topapp.txt"
#endif

/* advanced/scene: historical scene-aware frequency mode; smart: Kin+ABS policy. */
enum limit_mode { LIMIT_ADVANCED, LIMIT_BASIC, LIMIT_OFF, LIMIT_SMART };
#ifndef KTU_CPU_ROOT
#define KTU_CPU_ROOT "/sys/devices/system/cpu"
#endif
#ifndef KTU_WALT_CAP_NODE
#define KTU_WALT_CAP_NODE "/proc/sys/walt/sched_high_perf_cluster_freq_cap"
#endif

struct conf {
    int interval_sec;
    int pct_big, pct_mid2, pct_mid, pct_little;
    int soc_layout; /* Profiles: three clusters use MID, legacy uses MID2. */
    int app_percent[APP_STRATEGY_COUNT][5]; /* big/mid2/mid/little/GPU */
    /* Indexed by category; only screen-off selects the APP_DEFAULT row. */
    unsigned long scene_cap[APP_STRATEGY_COUNT][5]; /* kHz x 4, Hz; zero = fallback */
    int dry_run;
    char config[256];
    char module_dir[256];
    char log_level[16];
    char fg_ignore_pkgs[2048];
    int scene_enabled;
    int walt_cap_enabled;
    int gpu_cap_enabled, gpu_pct;
    int smart_learning_off;
    enum em_mode energy;
    enum limit_mode limit_mode;
};

enum cpu_note { CPU_NONE, CPU_SETTLING, CPU_EXTERNAL, CPU_FLOOR, CPU_SUFFICIENT, CPU_IO };

struct policy {
    int id;
    char max_path[160];
    char min_path[160], cur_path[160];
    unsigned long avail_max;
    /* Includes optional boost bins. Never use it to rescale normal profiles. */
    unsigned long hardware_max;
    unsigned long avail[64];
    int navail;
    unsigned long limit, scene_limit;
    unsigned long em_candidate, em_selected, compat_candidate, compat_selected;
    unsigned long em_held; /* An existing receipt, never a new AUTO observation. */
    unsigned long auto_base, auto_choice;
    enum smart_state auto_load;
    enum em_abi auto_source;
    int auto_count;
    int smart_reduced;
    unsigned long baseline_max;
    unsigned long owned_max;
    unsigned long last_observed_max;
    unsigned long pending_from, pending_target;
    long long pending_until;
    enum cpu_note note;
    int owns_cap;
    char yielded_context[160];
    /* Never infer an actor from the effective QoS value. */
    struct {
        unsigned long hw_min, previous_full;
        int at_bottom, stable, error, retries, have_id;
        long long retry_at;
        struct stat node;
        const char *reason;
    } guard;
};

static struct conf g_c;
static struct policy g_pol[MAX_POL];
static int g_npol;
static volatile sig_atomic_t g_stop;

static char g_fg[256];
static char g_fg_src[32];
static char g_game_pkg[256];  /* Independent of the focused window. */
static struct game_presence g_game_presence;
static int g_watch_game_presence, g_screen_confirmed;
static int g_fg_confirmed_for_game; /* A private hint or an exact main process in top-app. */
static char g_games_path[512], g_app_policies_path[512];
static struct app_policies g_app_policies;
static struct smart_policy g_smart;
static struct smart_sampler g_smart_sampler;
static struct smart_decision g_smart_decision;
static struct smart_sample g_smart_sample;
static char g_smart_path[512];
static int g_smart_active;

/* Loaded only for the opt-in smart extension or the read-only preview. */
static struct em_curve g_curves[MAX_POL];
static struct em_window g_em_window;
static int g_em_ready, g_em_load_attempts;
static int g_em_compat_ready, g_em_compat_candidates, g_em_compat_selected, g_em_streak;
static const char *g_em_reason = "off";
static long long g_em_retry_ms;
static int g_passive_enabled;
static struct po_ctx g_passive;
_Static_assert(MAX_POL == PO_MAX, "observer policy count");

struct file_stamp {
    dev_t dev;
    ino_t ino;
    off_t size;
    struct timespec modified;
};
static struct file_stamp g_app_policy_stamps[3];
static int g_app_policies_loaded, g_app_policies_failed;

static struct {
    int static_pct, camera_pct, nav_pct, reading_pct;
    int social_pct, music_pct, media_pct;
} g_scene;

static int g_screen_on = 1;
static char g_scene_name[32];
static char g_log_path[512];
static char g_cap_journal_path[512], g_boot_id[64];
static unsigned int g_config_generation;
static struct gpu_cap g_gpu_cap;
static int g_gpu_supported, g_gpu_ready;
static int g_log_stopping;
static char g_gpu_last[40];
/* A short gap may retain a stricter GPU ceiling, never a package identity,
 * CPU policy, game exemption, or a request to raise a cap. */
#define GPU_GAP_MS 3200
struct gpu_gap { long long last_ms; unsigned long hz; int held; };
static struct gpu_gap g_gpu_gap;
static long long g_config_stamp;
static unsigned long long g_writer_start;
static struct walt_cap g_walt_cap;
static int g_walt_order[MAX_POL];
static int g_walt_cap_ready, g_walt_order_ready, g_walt_order_count;
static int g_walt_update_failed;
static long long g_walt_retry_at;

static struct device_info g_dev;
static int g_dev_ok;
static int g_lock_fd = -1;
static char g_exe[512];

static void mkdir_p(const char *path);
static int read_all(const char *path, char *buf, size_t n);
static void current_context(char *out, size_t n);
static int exempt_scene(void);
static int walt_node_present(void);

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

/* Diagnostic bookkeeping only. Never throttle sysfs reads, journals or status. */
#define LOG_WINDOW_MS (5 * 60 * 1000)
struct log_window { long long next; unsigned count; };

/* Return the number of events covered by this line, including this event. */
static unsigned log_event(struct log_window *w, long long now)
{
    if (w->count < UINT_MAX) ++w->count;
    if (now < w->next) return 0;
    unsigned n = w->count;
    w->count = 0;
    w->next = now + LOG_WINDOW_MS;
    return n;
}

/* Keep independent windows for routine transitions, external takeovers and
 * each error reason. Flapping back to 'active' must not re-arm an error or
 * swallow the first takeover. Identical samples aren't events. */
struct backend_log {
    char last[64];
    struct log_window normal, external, node_io, topology, cpu_io;
};
static unsigned backend_log_event(struct backend_log *log, const char *state, const char *reason)
{
    char key[sizeof log->last];
    snprintf(key, sizeof key, "%s/%s", state, reason);
    if (!strcmp(log->last, key) && strcmp(state, "unavailable")) return 0;
    snprintf(log->last, sizeof log->last, "%s", key);
    struct log_window *window = &log->normal;
    if (!strcmp(state, "yielded")) window = &log->external;
    if (!strcmp(state, "unavailable"))
        window = !strcmp(reason, "topology") ? &log->topology :
                 !strcmp(reason, "cpu_io") ? &log->cpu_io : &log->node_io;
    return log_event(window, now_ms());
}

/* Keep one bounded predecessor instead of erasing all diagnostic history.
 * If rotation/reopen fails, stderr stays on the old inode and is not truncated. */
static void rotate_log(void)
{
    char previous[sizeof g_log_path + 8];
    snprintf(previous, sizeof previous, "%s.1", g_log_path);
    int err = 0;
    if (rename(g_log_path, previous) != 0) err = errno;
    else {
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd < 0) err = errno;
        else {
            if (fd != STDERR_FILENO) {
                if (dup2(fd, STDERR_FILENO) < 0) err = errno;
                close(fd);
            }
        }
        if (err) (void)rename(previous, g_log_path);
    }
    if (err) {
        static struct log_window failures;
        if (log_event(&failures, now_ms())) log_msg("日志轮转失败，保留原日志：%s", strerror(err));
    } else log_msg("日志已轮转，前一段保留于 powerd.log.1");
}

static const char *mode_name(enum limit_mode mode)
{
    return mode == LIMIT_OFF ? "off" : mode == LIMIT_SMART ? "smart" :
           mode == LIMIT_BASIC ? "basic" : "advanced";
}

static long long boottime_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int poll_interval(void)
{
    return g_c.interval_sec < 1 ? 1 : g_c.interval_sec > 60 ? 60 : g_c.interval_sec;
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
    char buf[64], *end;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t n;
    do { n = read(fd, buf, sizeof buf); } while (n < 0 && errno == EINTR);
    int saved = errno;
    close(fd);
    if (n <= 0 || (size_t)n == sizeof buf || memchr(buf, 0, n) ||
        buf[0] < '0' || buf[0] > '9') { errno = n < 0 ? saved : EINVAL; return 0; }
    buf[n] = 0;
    errno = 0;
    unsigned long v = strtoul(buf, &end, 10);
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (errno || *end || v < 10000 || v > 10000000) { errno = EINVAL; return 0; }
    return v;
}

static int write_ceiling_fd(int fd, unsigned long value)
{
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%lu\n", value);
    ssize_t w;
    do { w = write(fd, buf, (size_t)len); } while (w < 0 && errno == EINTR);
    if (w == len) return 0;
    if (w >= 0) errno = EIO;
    return -1;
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

static int gpu_pct_value(const char *value)
{
    char *end;
    long n = strtol(value, &end, 10);
    return end != value && !*end && n >= 1 && n <= 100 ? (int)n : 70;
}

/* Each row is an absolute hardware percentage, not a multiplier of the
 * global cap. Reject the entire row on malformed or missing fields. */
static void parse_app_cap(const char *v, int out[5])
{
    int row[5];
    memset(out, 0, sizeof row);
    for (int i = 0; i < 5; ++i) {
        size_t digits = strspn(v, "0123456789");
        if (!digits || digits > 3 || v[digits] != (i == 4 ? '\0' : ',')) return;
        row[i] = atoi(v);
        if (row[i] < 1 || row[i] > 100) return;
        v += digits + 1;
    }
    memcpy(out, row, sizeof row);
}

/* Keep the same ten-digit limit as conf_set (covers GHz in Hz). Reject
 * signs, empty columns, overflow and suffixes before publishing any field. */
static void parse_scene_cap(const char *v, unsigned long out[5])
{
    unsigned long row[5];
    memset(out, 0, sizeof row);
    for (int i = 0; i < 5; ++i) {
        size_t digits = strspn(v, "0123456789");
        if (!digits || digits > 10 || v[digits] != (i == 4 ? '\0' : ',')) return;
        errno = 0;
        row[i] = strtoul(v, NULL, 10);
        if (errno) return;
        v += digits + 1;
    }
    memcpy(out, row, sizeof row);
}

static const char *const scene_cap_keys[APP_STRATEGY_COUNT] = {
    [APP_DEFAULT] = "SCENE_STATIC_CAP", [APP_MEDIA] = "SCENE_MEDIA_CAP",
    [APP_MUSIC] = "SCENE_MUSIC_CAP", [APP_SOCIAL] = "SCENE_SOCIAL_CAP",
    [APP_READING] = "SCENE_READING_CAP", [APP_NAVIGATION] = "SCENE_NAV_CAP",
    [APP_CAMERA] = "SCENE_CAMERA_CAP"
};

static void load_conf(const char *path, struct conf *c)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    int walt_cap_enabled = 1, gpu_cap_enabled = 0, gpu_pct = 70, smart_learning_off = 0;
    enum limit_mode mode = LIMIT_ADVANCED;
    enum em_mode energy = EM_OFF;
    int passive = 0, soc_layout = 0;
    int caps[APP_STRATEGY_COUNT][5] = {{0}};
    unsigned long scene_caps[APP_STRATEGY_COUNT][5] = {{0}};
    static const char *const keys[] = {
        [APP_MEDIA] = "MEDIA", [APP_MUSIC] = "MUSIC", [APP_SOCIAL] = "SOCIAL",
        [APP_READING] = "READING", [APP_NAVIGATION] = "NAV", [APP_CAMERA] = "CAMERA"
    };
    int have_fg_ignore = 0;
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
        else if (!strcmp(k, "KTU_SOC_LAYOUT")) soc_layout = !strcmp(v, "1");
        else if (!strncmp(k, "APP_CAP_", 8)) {
            for (int j = APP_MEDIA; j <= APP_CAMERA; ++j)
                if (!strcmp(k + 8, keys[j])) parse_app_cap(v, caps[j]);
        }
        else if (!strcmp(k, "LIMIT_MODE")) {
            if (!strcmp(v, "off")) mode = LIMIT_OFF;
            else if (!strcmp(v, "smart")) mode = LIMIT_SMART;
            else if (!strcmp(v, "basic")) mode = LIMIT_BASIC; /* Legacy no-multiplier configuration. */
            else if (!strcmp(v, "advanced") || !strcmp(v, "scene")) mode = LIMIT_ADVANCED;
        }
        else if (!strcmp(k, "SMART_LEARN")) smart_learning_off = !strcmp(v, "0");
        else if (!strcmp(k, "SMART_PASSIVE")) passive = !strcmp(v, "1");
        else if (!strcmp(k, "SMART_EM")) energy = !strcmp(v, "apply") ? EM_APPLY :
                                                 !strcmp(v, "observe") ? EM_OBSERVE :
                                                 !strcmp(v, "compat") ? EM_COMPAT : !strcmp(v, "auto") ? EM_AUTO : EM_OFF;
        else if (!strcmp(k, "WALT_CAP_ENABLED")) walt_cap_enabled = !strcmp(v, "1");
        else if (!strcmp(k, "GPU_CAP_ENABLED")) gpu_cap_enabled = !strcmp(v, "1");
        else if (!strcmp(k, "GPU_PCT")) gpu_pct = gpu_pct_value(v);
        else if (!strcmp(k, "SCENE_STATIC_PCT")) g_scene.static_pct = atoi(v);
        else if (!strcmp(k, "SCENE_CAMERA_PCT")) g_scene.camera_pct = atoi(v);
        else if (!strcmp(k, "SCENE_NAV_PCT")) g_scene.nav_pct = atoi(v);
        else if (!strcmp(k, "SCENE_READING_PCT")) g_scene.reading_pct = atoi(v);
        else if (!strcmp(k, "SCENE_SOCIAL_PCT")) g_scene.social_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MUSIC_PCT")) g_scene.music_pct = atoi(v);
        else if (!strcmp(k, "SCENE_MEDIA_PCT")) g_scene.media_pct = atoi(v);
        else if (!strncmp(k, "SCENE_", 6)) {
            for (int j = 0; j < APP_STRATEGY_COUNT; ++j)
                if (scene_cap_keys[j] && !strcmp(k, scene_cap_keys[j]))
                    parse_scene_cap(v, scene_caps[j]);
        }
        else if (!strcmp(k, "FG_IGNORE_PKGS")) {
            snprintf(c->fg_ignore_pkgs, sizeof c->fg_ignore_pkgs, "%s", v);
            have_fg_ignore = 1;
        }
    }
    if (!ferror(f)) {
        if (!have_fg_ignore) c->fg_ignore_pkgs[0] = 0;
        c->walt_cap_enabled = walt_cap_enabled;
        c->gpu_cap_enabled = gpu_cap_enabled;
        c->gpu_pct = gpu_pct;
        c->soc_layout = soc_layout;
        memcpy(c->app_percent, caps, sizeof caps);
        memcpy(c->scene_cap, scene_caps, sizeof scene_caps);
        c->smart_learning_off = smart_learning_off;
        if (c->energy != energy || c->limit_mode != mode) {
            g_em_window = (struct em_window){0};
            g_em_ready = g_em_load_attempts = 0;
            g_em_retry_ms = 0;
            memset(g_curves, 0, sizeof g_curves);
        }
        g_passive_enabled = passive;
        po_clear(&g_passive, passive ? "reset" : "off");
        c->energy = energy;
        c->limit_mode = mode;
    }
    fclose(f);
}

static struct file_stamp source_stamp(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return (struct file_stamp){0};
    return (struct file_stamp){st.st_dev, st.st_ino, st.st_size, st.st_mtim};
}

static int same_stamp(struct file_stamp a, struct file_stamp b)
{
    return a.dev == b.dev && a.ino == b.ino && a.size == b.size &&
           a.modified.tv_sec == b.modified.tv_sec && a.modified.tv_nsec == b.modified.tv_nsec;
}

static void reload_app_policies(void)
{
    struct file_stamp next[3] = {source_stamp(g_c.config), source_stamp(g_games_path),
                                 source_stamp(g_app_policies_path)};
    int changed = !g_app_policies_loaded || g_app_policies_failed;
    for (size_t i = 0; i < 3; ++i) changed |= !same_stamp(next[i], g_app_policy_stamps[i]);
    if (!changed) return;
    g_gpu_gap = (struct gpu_gap){0};
    g_game_presence = (struct game_presence){0};
    if (app_policies_load(&g_app_policies, g_c.config, g_games_path, g_app_policies_path) != 0) {
        if (!g_app_policies_failed) log_msg("应用策略读取失败，保留上次有效快照");
        g_app_policies_failed = 1;
        return;
    }
    memcpy(g_app_policy_stamps, next, sizeof next);
    g_app_policies_loaded = 1;
    g_app_policies_failed = 0;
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
        snprintf(p->cur_path, sizeof p->cur_path, "%s/scaling_cur_freq", dir);
        snprintf(path, sizeof path, "%s/scaling_available_frequencies", dir);
        if (read_all(path, buf, sizeof buf) == 0 && strlen(buf) < sizeof buf - 1) {
            char *save = NULL;
            for (char *t = strtok_r(buf, " \r\n\t", &save); t; t = strtok_r(NULL, " \r\n\t", &save)) {
                char *end;
                errno = 0;
                unsigned long v = strtoul(t, &end, 10);
                if (*t < '0' || *t > '9' || *end || errno || v < 10000 || v > 10000000 || p->navail == 64) {
                    p->navail = 0; p->avail_max = 0; break;
                }
                if (v > p->avail_max) p->avail_max = v;
                p->avail[p->navail++] = v;
            }
            for (int a = 0; a < p->navail; a++) for (int b = a + 1; b < p->navail; b++)
                if (p->avail[b] < p->avail[a]) { unsigned long t = p->avail[a]; p->avail[a] = p->avail[b]; p->avail[b] = t; }
        }
        snprintf(path, sizeof path, "%s/cpuinfo_min_freq", dir);
        p->guard.hw_min = read_ul(path);
        snprintf(path, sizeof path, "%s/cpuinfo_max_freq", dir);
        p->hardware_max = read_ul(path);
        if (p->hardware_max < p->avail_max) p->hardware_max = p->avail_max;
        if (!p->avail_max) p->avail_max = p->hardware_max;
        if (!lstat(p->max_path, &p->guard.node) && S_ISREG(p->guard.node.st_mode)) p->guard.have_id = 1;
        if (p->avail_max) g_npol++;
    }
    for (int a = 0; a < g_npol; a++) for (int b = a + 1; b < g_npol; b++)
        if (g_pol[b].avail_max < g_pol[a].avail_max) { struct policy t = g_pol[a]; g_pol[a] = g_pol[b]; g_pol[b] = t; }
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
        "android.process", "ttsengine", "ttsaccessibility", "accessibilityengine", "accessibilityservice",
        "sandboxed_process", "privileged_process"};
    if (!valid_package_name(pkg)) return 1;
    /* On OnePlus the persistent call UI remains in top-app off-call. It is
     * not proof of focus; an actual call window can still report via a11y. */
    if (!strcmp(pkg, "com.android.incallui")) return 1;
    for (size_t i = 0; i < sizeof fragments / sizeof fragments[0]; i++)
        if (strstr(pkg, fragments[i])) return 1;
    if (!strcmp(pkg, "com.oplus.keyboard") || !strcmp(pkg, "com.tencent.qqpinyin") ||
        !strncmp(pkg, "com.baidu.input", 15) || strstr(pkg, ".inputmethod")) return 1;
    if (!strncmp(pkg, "com.google.android.webview", 26)) return 1;
    return 0;
}

static int read_fresh_push(const char *path, long long ttl_ms, char *out, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    struct timespec clock;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size >= (off_t)n ||
        st.st_size > 256 || clock_gettime(CLOCK_REALTIME, &clock) != 0) { close(fd); return -1; }
    long long stamp = (long long)st.st_mtim.tv_sec * 1000LL + st.st_mtim.tv_nsec / 1000000;
    long long age = (long long)clock.tv_sec * 1000LL + clock.tv_nsec / 1000000 - stamp;
    if (age < -1000 || age >= ttl_ms) { close(fd); return -1; }
    ssize_t r;
    do { r = read(fd, out, n - 1); } while (r < 0 && errno == EINTR);
    close(fd);
    if (r <= 0 || r != st.st_size || memchr(out, '\0', (size_t)r)) return -1;
    /* Only one record. Validate a legacy process suffix before discarding it;
     * otherwise a second line can be hidden after ':' and bypass validation. */
    if (r && out[r - 1] == '\n') r--;
    if (r && out[r - 1] == '\r') r--;
    if (memchr(out, '\n', (size_t)r) || memchr(out, '\r', (size_t)r)) return -1;
    out[r] = 0;
    char *colon = strchr(out, ':');
    if (colon) {
        const char *s = colon + 1;
        if (!*s || s[strspn(s, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_.")]) return -1;
        *colon = 0;
    }
    return valid_package_name(out) ? 0 : -1;
}

static int scan_cgroup(const char *path, char *out, size_t n, int *has_main)
{
    *has_main = 0;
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
    char extra;
    ssize_t more;
    do { more = read(fd, &extra, 1); } while (more < 0 && errno == EINTR);
    close(fd);
    if (more != 0) return -3; /* Full candidate list required before accepting a fallback. */
    buf[used] = 0;
    char found[256] = {0};
    char *save = NULL;
    for (char *t = strtok_r(buf, "\n", &save); t; t = strtok_r(NULL, "\n", &save)) {
        char *end = NULL; long pid = strtol(t, &end, 10);
        if (end == t || *end || pid <= 0 || pid > 4194304) continue;
        char proc[512], cmd[512];
        int len = snprintf(proc, sizeof proc, "%s/%ld/cmdline", KTU_TOP_APP_PROC_ROOT, pid);
        if (len < 0 || (size_t)len >= sizeof proc || read_all(proc, cmd, sizeof cmd) != 0) continue;
        trim_value(cmd);
        /* Kin TopAppCandidates: WebView sandbox/privileged helpers are not a
         * second focused app; inspect suffix before stripping process name. */
        if (strstr(cmd, ":sandboxed_process") || strstr(cmd, ":privileged_process")) continue;
        char *colon = strchr(cmd, ':'); if (colon) *colon = 0;
        if (helper_process(cmd)) continue;
        if (strlen(cmd) >= sizeof found) return -2;
        if (!found[0]) memcpy(found, cmd, strlen(cmd) + 1);
        else if (strcmp(found, cmd)) return -2; /* Multi-package cpuset is ambiguous. */
        if (!colon) *has_main = 1;
    }
    if (!found[0]) return -1;
    snprintf(out, n, "%s", found);
    return 0;
}

static int read_top_app(char *out, size_t n, int *has_main)
{
    /* cgroup.procs wins; tasks is only the missing/empty-node fallback. */
    int r = scan_cgroup(KTU_TOP_APP_PROCS, out, n, has_main);
    if (r == -1) r = scan_cgroup(KTU_TOP_APP_TASKS, out, n, has_main);
    return r;
}

static void detect_foreground(void)
{
    char buf[512]; /* 255-byte package plus optional newline, whitespace or process suffix. */
    g_fg[0] = g_fg_src[0] = 0;
    g_fg_confirmed_for_game = 0;
    if (read_fresh_push(KTU_FG_APP, FG_PRIVATE_TTL_MS, buf, sizeof buf) == 0) {
        if (strlen(buf) >= sizeof g_fg) return;
        memcpy(g_fg, buf, strlen(buf) + 1);
        snprintf(g_fg_src, sizeof g_fg_src, "freqcap_accessibility");
        g_fg_confirmed_for_game = 1;
        return;
    }
    int has_main;
    int r = read_top_app(buf, sizeof buf, &has_main);
    if (r == 0) {
        if (strlen(buf) >= sizeof g_fg) return;
        memcpy(g_fg, buf, strlen(buf) + 1);
        snprintf(g_fg_src, sizeof g_fg_src, "top_app_cpuset");
        g_fg_confirmed_for_game = has_main;
        return;
    }
    /* Legacy FreqCap hints are a last resort on ROMs with no usable group.
     * Never choose a file over an ambiguous or truncated kernel snapshot. */
    if (r == -1 && (read_fresh_push(KTU_FG_PUSH, FG_LEGACY_TTL_MS, buf, sizeof buf) == 0 ||
                    read_fresh_push(KTU_FG_PUSH_ALT, FG_LEGACY_TTL_MS, buf, sizeof buf) == 0)) {
        if (strlen(buf) >= sizeof g_fg) return;
        memcpy(g_fg, buf, strlen(buf) + 1);
        snprintf(g_fg_src, sizeof g_fg_src, "freqcap_legacy");
    }
}

static bool is_background_game(const char *pkg, void *unused)
{
    (void)unused;
    return app_policies_find(&g_app_policies, pkg) == APP_GAME && !foreground_blacklisted(pkg);
}

static enum app_strategy g_app_scope;
static const unsigned long *g_scene_cap;

static int scene_pct(void)
{
    g_scene_cap = NULL;
    g_app_scope = APP_DEFAULT;
    snprintf(g_scene_name, sizeof g_scene_name, "interactive");
    g_game_pkg[0] = '\0';
    const char *pkg = g_fg;
    enum app_strategy strategy = app_policies_find(&g_app_policies, pkg);
    if (strategy == APP_BLACKLIST || (pkg[0] && foreground_blacklisted(pkg))) {
        snprintf(g_scene_name, sizeof g_scene_name, "blacklist");
        return 100;
    }
    if (strategy == APP_GAME && g_fg_confirmed_for_game) {
        snprintf(g_game_pkg, sizeof g_game_pkg, "%s", pkg);
        snprintf(g_scene_name, sizeof g_scene_name, "game");
        return 100;
    }
    /* A non-game focus (including unknown) does not end a running game.
     * Do not let background-only evidence override the existing screen-off policy. */
    if (!g_screen_on || !g_screen_confirmed) g_game_presence = (struct game_presence){0};
    else if (g_watch_game_presence && !g_app_policies_failed && g_app_policies.game_count) {
        const char *game = game_presence_update(&g_game_presence, KTU_TOP_APP_PROC_ROOT,
                                                now_ms(), is_background_game, NULL);
        if (game) {
            snprintf(g_game_pkg, sizeof g_game_pkg, "%s", game);
            snprintf(g_scene_name, sizeof g_scene_name, "game");
            return 100;
        }
    }
    if (g_c.limit_mode == LIMIT_BASIC && !g_c.scene_enabled) {
        snprintf(g_scene_name, sizeof g_scene_name, "basic");
        return 100;
    }
    if (!g_c.scene_enabled) return 100;
    if (!g_screen_on) {
        snprintf(g_scene_name, sizeof g_scene_name, "static");
        g_scene_cap = g_c.scene_cap[APP_DEFAULT];
        return g_scene.static_pct;
    }
    if (!pkg[0]) {
        snprintf(g_scene_name, sizeof g_scene_name, "unknown");
        return 100;
    }
    const char *name = NULL;
    int pct = 100;
    switch (strategy) {
    case APP_MEDIA: name = "media"; pct = g_scene.media_pct; break;
    case APP_MUSIC: name = "music"; pct = g_scene.music_pct; break;
    case APP_SOCIAL: name = "social"; pct = g_scene.social_pct; break;
    case APP_READING: name = "reading"; pct = g_scene.reading_pct; break;
    case APP_NAVIGATION: name = "navigation"; pct = g_scene.nav_pct; break;
    case APP_CAMERA: name = "camera"; pct = g_scene.camera_pct; break;
    default: break;
    }
    if (name) {
        snprintf(g_scene_name, sizeof g_scene_name, "%s", name);
        g_scene_cap = g_c.scene_cap[strategy];
        if (g_c.app_percent[strategy][0]) g_app_scope = strategy;
        /* A corrupt new-format row must not re-enable compounded limits. */
        else if (g_c.soc_layout) return 100;
    }
    return pct;
}

static int effective_gpu_pct(void)
{
    return g_app_scope != APP_DEFAULT ? g_c.app_percent[g_app_scope][4] : g_c.gpu_pct;
}

enum cluster_slot { CL_BIG, CL_MID2, CL_MID, CL_LITTLE };
static enum cluster_slot cluster_slot_for_index(int idx, int total)
{
    if (total <= 1 || idx == total - 1) return CL_BIG;
    if (idx == 0) return CL_LITTLE;
    if (total == 3 && g_c.soc_layout) return CL_MID;
    if (idx == total - 2) return g_c.pct_mid2 ? CL_MID2 : CL_MID;
    if (idx == total - 3) return CL_MID;
    return CL_LITTLE;
}

static int pct_for_index(int idx, int total)
{
    switch (cluster_slot_for_index(idx, total)) {
    case CL_BIG: return total <= 1 && g_c.pct_big <= 0 ? 100 : g_c.pct_big;
    case CL_MID2: return g_c.pct_mid2;
    case CL_MID: return g_c.pct_mid;
    case CL_LITTLE: return g_c.pct_little;
    }
    return 100;
}

static void print_clusters(void)
{
    static const char *const names[] = {"big", "mid2", "mid", "little"};
    discover();
    fputs("{\"cpu\":[", stdout);
    for (int i = 0; i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        char path[192], cpus[192] = "";
        snprintf(path, sizeof path, "%s/cpufreq/policy%d/related_cpus", KTU_CPU_ROOT, p->id);
        if (read_all(path, cpus, sizeof cpus) == 0) trim_value(cpus);
        else cpus[0] = 0;
        if (strspn(cpus, "0123456789, -") != strlen(cpus)) cpus[0] = 0;
        printf("%s{\"pol\":\"policy%d\",\"idx\":%d,\"key\":\"%s\",\"cpus\":\"%s\",\"pct\":%d,\"max\":%lu,"
               "\"hardware_max_khz\":%lu,\"freqs\":[",
               i ? "," : "", p->id, i, names[cluster_slot_for_index(i, g_npol)], cpus,
               pct_for_index(i, g_npol), p->avail_max, p->hardware_max);
        for (int j = 0; j < p->navail; ++j) printf("%s%lu", j ? "," : "", p->avail[j]);
        fputs("]}", stdout);
    }
    int support = gpu_cap_probe(&g_gpu_cap) == 0;
    unsigned long max = support && g_gpu_cap.frequency_count ?
        g_gpu_cap.frequencies_hz[g_gpu_cap.frequency_count - 1] : 0;
    printf("],\"gpu\":{\"supported\":%s,\"backend\":\"%s\",\"max_hz\":%lu,\"frequencies_hz\":[",
           support ? "true" : "false", support ? g_gpu_cap.backend : "", max);
    for (size_t j = 0; support && j < g_gpu_cap.frequency_count; ++j)
        printf("%s%lu", j ? "," : "", g_gpu_cap.frequencies_hz[j]);
    puts("]}}");
}

static unsigned long snap_limit(const struct policy *p, unsigned long value)
{
    if (!p->navail) return value;
    unsigned long best = p->avail[0];
    for (int i = 0; i < p->navail; i++) if (p->avail[i] <= value) best = p->avail[i];
    return best;
}

static void read_curves(void)
{
    int fd = em_open_root();
    g_em_ready = 0;
    for (int i = 0; i < g_npol; ++i) {
        const struct policy *p = g_pol + i;
        em_load(g_curves + i, fd, KTU_CPU_ROOT, p->id, p->avail, p->navail, p->avail_max);
        g_em_ready += g_curves[i].status == EM_READY;
    }
    if (fd >= 0) close(fd);
}

static void print_energy_plan(void)
{
    discover();
    read_curves();
    printf("{\"schema\":1,\"source\":\"kernel_em\",\"measured\":false,\"writes\":false,"
           "\"configured\":\"%s\",\"ready\":%d,\"columns\":[\"khz\",\"capacity\",\"model_uw\",\"cost\",\"inefficient\"],\"cpu\":[",
           em_mode_name(g_c.energy), g_em_ready);
    for (int i = 0; i < g_npol; ++i) {
        if (i) putchar(',');
        em_print_policy(g_curves + i, g_pol[i].id);
    }
    /* Never populate a power curve with inferred numbers. The separate
     * compat_khz map contains verified regular cpufreq tables only. */
    fputs("],\"compat_khz\":{", stdout);
    int emitted = 0;
    for (int i = 0; i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        if (g_curves[i].status == EM_READY || !em_regular_verified(KTU_CPU_ROOT, p->id,
                p->avail, p->navail, p->avail_max)) continue;
        printf("%s\"policy%d\":[", emitted++ ? "," : "", p->id);
        for (int j = 0; j < p->navail; ++j) printf("%s%lu", j ? "," : "", p->avail[j]);
        putchar(']');
    }
    puts("}}");
}

static enum em_action energy_decision(void)
{
    const struct smart_sample *s = &g_smart_sample;
    g_em_compat_ready = g_em_compat_candidates = g_em_compat_selected = g_em_streak = 0;
    g_em_reason = NULL;
    if (g_c.limit_mode != LIMIT_SMART || g_c.energy == EM_OFF || g_app_scope) g_em_reason = "off";
    else if (!g_screen_confirmed || !g_screen_on) g_em_reason = "screen";
    else if (s->game || s->exempt) g_em_reason = "exempt";
    else if (!g_fg_confirmed_for_game || g_app_policies_failed || !g_fg[0]) g_em_reason = "foreground";
    else if (!g_smart_active) g_em_reason = "sampling";
    if (g_em_reason) {
        g_em_window = (struct em_window){0};
        return EM_BYPASS;
    }
    /* Retry late mounts at most once per minute for the first three probes,
     * then every 10 minutes. No new mounts, no filesystem changes. */
    const long long now = s->ms;
    if (g_em_ready < g_npol && now >= g_em_retry_ms) {
        read_curves();
        if (g_em_load_attempts < 3) ++g_em_load_attempts;
        g_em_retry_ms = now + (g_em_load_attempts < 3 ? 60000 : 600000);
    }
    if (g_c.energy == EM_APPLY && !g_em_ready) {
        g_em_reason = "no_model";
        g_em_window = (struct em_window){0};
        return EM_BYPASS;
    }
    if (g_c.energy == EM_COMPAT && g_em_ready == g_npol) {
        g_em_reason = "all_native";
        g_em_window = (struct em_window){0};
        return EM_BYPASS;
    }
    enum em_action action = em_gate(&g_em_window, s, g_smart_decision.state, g_fg, g_config_generation);
    g_em_streak = g_em_window.streak;
    if (s->interval_sec < 1 || s->interval_sec > 5) g_em_reason = "interval";
    else if (!s->discharging) g_em_reason = "power";
    else if (s->cpu_pct < 0 || s->cpu_peak_pct < 0 || s->gpu_pct < 0 ||
             (s->skin_mc < 5000 && s->soc_mc < 5000)) g_em_reason = "sensor";
    else if (action == EM_HOLD || s->skin_mc >= 40000 || s->soc_mc >= 75000) g_em_reason = "thermal";
    else if (s->cpu_pct > 35 || s->cpu_weighted_pct > 35 || s->cpu_peak_pct > 60 || s->gpu_pct > 40 ||
             (g_smart_decision.state != SMART_LIGHT_IDLE && g_smart_decision.state != SMART_MODERATE))
        g_em_reason = "load";
    else if (g_c.energy == EM_COMPAT && g_smart_decision.state != SMART_LIGHT_IDLE) {
        g_em_window.streak = g_em_streak = 0;
        g_em_reason = "load";
        return EM_BYPASS;
    } else if (action == EM_BYPASS) g_em_reason = "warming";
    else g_em_reason = "no_step";
    return action;
}

static void observe_missing_domains(void)
{
    if (!g_passive_enabled || g_c.energy == EM_OFF || g_c.limit_mode != LIMIT_SMART) {
        if (g_passive.first_ms || !g_passive.report.state || strcmp(g_passive.report.state, "off"))
            po_clear(&g_passive, "off");
        return;
    }
    if (!g_smart_active || !g_screen_on || !g_screen_confirmed || !g_fg_confirmed_for_game ||
        g_app_policies_failed || !g_fg[0] || !g_em_load_attempts || !g_npol ||
        (g_smart_decision.state != SMART_LIGHT_IDLE && g_smart_decision.state != SMART_MODERATE)) {
        po_clear(&g_passive, "guard");
        return;
    }
    if (g_em_ready == g_npol) {
        po_clear(&g_passive, "model");
        return;
    }
    struct po_domain inputs[MAX_POL] = {0};
    for (int i = 0; i < g_npol; ++i) {
        inputs[i] = (struct po_domain){g_pol[i].id, g_pol[i].navail, g_pol[i].avail,
                                        g_curves[i].status != EM_READY};
    }
    po_tick(&g_passive, &g_smart_sample, g_fg, g_config_generation, inputs, g_npol);
}

/* Only the daemon advances this state, never UI reads or passive battery data.
 * em_gate has already rejected gaps, foreground/config changes and vetoes. */
static void auto_candidate(struct policy *p, const struct em_curve *curve, enum em_action action)
{
    const unsigned long choice = p->em_candidate ? p->em_candidate : p->compat_candidate;
    if (g_c.energy != EM_AUTO || action != EM_COMPARE || !choice || choice >= p->limit) {
        p->auto_count = 0;
        return;
    }
    /* The compatibility branch verified its table immediately before this call. */
    if (p->em_candidate && !em_regular_verified(KTU_CPU_ROOT, p->id, p->avail, p->navail, p->avail_max)) {
        p->auto_count = 0;
        p->em_candidate = 0;
        g_em_reason = "table";
        return;
    }
    enum em_abi source = p->em_candidate ? curve->abi : EM_ABI_UNKNOWN;
    if (p->auto_base != p->limit || p->auto_choice != choice || p->auto_source != source ||
        p->auto_load != g_smart_decision.state) p->auto_count = 0;
    p->auto_base = p->limit;
    p->auto_choice = choice;
    p->auto_source = source;
    p->auto_load = g_smart_decision.state;
    if (p->auto_count < EM_AUTO_SAMPLES) ++p->auto_count;
}

static int g_notification;
static void compute_limits(void)
{
    int scene = scene_pct();
    g_smart_active = 0;
    if (g_c.limit_mode == LIMIT_SMART) {
        int exempt = !strcmp(g_scene_name, "blacklist");
        int game = !strcmp(g_scene_name, "game");
        if (g_notification && g_smart_sample.ms && !game && !exempt && g_screen_on &&
            !g_smart_sample.game && !g_smart_sample.exempt && g_smart_sample.screen_on) {
            /* An app boundary cannot inherit earlier EM evidence. */
            g_em_window = (struct em_window){0};
        } else {
            struct smart_sample sample = smart_sample_read(&g_smart_sampler, boottime_ms(),
                                                           poll_interval(), g_screen_on, game, exempt);
            /* Transient/ambiguous foreground still gets real-time caps but must
             * not train the time-of-day model or count toward an EM decision. */
            sample.skip_learning = g_screen_on && (!g_screen_confirmed || !g_fg[0] ||
                                   !g_fg_confirmed_for_game || g_app_policies_failed);
            sample.learning_off = g_c.smart_learning_off;
            g_smart_sample = sample;
            g_smart_decision = smart_policy_tick(&g_smart, &sample);
        }
        g_smart_active = !game && !exempt && g_smart_decision.state != SMART_WAITING;
        if (!g_c.dry_run && g_smart.model_dirty && g_smart_path[0]) {
            char model[SMART_MODEL_BUFFER];
            if (smart_model_encode(&g_smart, model, sizeof model) > 0 && write_text(g_smart_path, model) == 0)
                g_smart.model_dirty = 0;
        }
    }
    /* Application rows replace, rather than multiply or clamp to, the
     * global profile. Keep sampling for a smooth return and the thermal veto.
     * Never use a global EM suggestion as a second app limiter. */
    if (g_app_scope != APP_DEFAULT) g_smart_active = 0;
    enum em_action energy = energy_decision();
    if (g_notification) {
        g_em_window = (struct em_window){0};
        g_em_streak = 0;
        energy = EM_BYPASS;
    }
    for (int i = 0; i < g_npol; i++) {
        struct policy *p = &g_pol[i];
        enum cluster_slot slot = cluster_slot_for_index(i, g_npol);
        unsigned long absolute = g_scene_cap ? g_scene_cap[slot] : 0;
        unsigned long v = absolute;
        if (!absolute) {
            int base = g_app_scope == APP_DEFAULT ? pct_for_index(i, g_npol) : g_c.app_percent[g_app_scope][slot];
            int scale = scene < 1 ? 1 : scene > 100 ? 100 : scene;
            int pct = base < 1 ? 1 : base > 100 ? scale : base * scale / 100;
            if (exempt_scene()) pct = 100;
            if (pct <= 0) pct = 1;
            v = p->avail_max * (unsigned long)pct / 100UL;
        }
        /* A full scene target releases our request instead of capping a
         * boost-capable CPU to the last regular OPP. Never write Boost. */
        const unsigned long top = p->hardware_max ? p->hardware_max : p->avail_max;
        const int full = absolute && absolute >= top;
        if (v > top) v = top;
        unsigned long normal = p->scene_limit = full ? top : snap_limit(p, v);
        /* Independent columns bypass ordinary SMART/EM, never thermal protection. */
        if ((!absolute && g_smart_active) || ((absolute || g_app_scope != APP_DEFAULT) &&
            g_c.limit_mode == LIMIT_SMART && g_smart_decision.state == SMART_SUSTAINED)) {
            unsigned long dynamic = smart_decision_cap_khz(&g_smart_decision, i, g_npol, p->avail_max);
            if (dynamic < v) v = dynamic;
        }
        p->limit = full && v == top ? top : snap_limit(p, v);
        /* em_gate checks same app, generation, interval and sensor validity.
         * A thermal HOLD may preserve an already selected OPP, including
         * compat/auto. Never turn it into evidence for a fresh selection. */
        if (energy == EM_HOLD && !absolute && g_c.energy != EM_OBSERVE) {
            if (p->em_selected || p->compat_selected)
                p->em_held = p->em_selected ? p->em_selected : p->compat_selected;
        } else p->em_held = 0;
        if (absolute) {
            p->em_candidate = p->em_selected = p->compat_candidate = p->compat_selected = 0;
            p->auto_count = 0;
            p->smart_reduced = p->limit < normal;
            continue;
        }
        unsigned long choice = p->limit;
        if (energy == EM_COMPARE && g_c.energy != EM_COMPAT)
            choice = em_suggest(&g_curves[i], p->limit, g_smart_decision.state);
        if (energy == EM_HOLD && g_c.energy == EM_OBSERVE && g_curves[i].status == EM_READY &&
            p->em_candidate && p->em_candidate < choice) choice = p->em_candidate;
        p->em_candidate = choice < p->limit ? choice : 0;
        p->em_selected = 0;
        p->compat_candidate = p->compat_selected = 0;
        /* No native model on this domain. The user must independently opt
         * into COMPAT before a suggestion can be used by apply_once(). */
        if (g_smart_active && g_em_load_attempts && g_curves[i].status != EM_READY &&
            (g_c.energy == EM_COMPAT || g_c.energy == EM_OBSERVE || g_c.energy == EM_AUTO) &&
            g_screen_on && g_screen_confirmed &&
            em_regular_verified(KTU_CPU_ROOT, p->id, p->avail, p->navail, p->avail_max)) {
            ++g_em_compat_ready;
            if (energy == EM_COMPARE && g_smart_decision.state == SMART_LIGHT_IDLE) {
                unsigned long step = em_compat_suggest(p->avail, p->navail, p->limit, g_smart_decision.state);
                if (step < p->limit) {
                    p->compat_candidate = step;
                    ++g_em_compat_candidates;
                }
            }
        }
        auto_candidate(p, &g_curves[i], energy);
        p->smart_reduced = p->limit < normal;
    }
    if (energy == EM_COMPARE && !g_em_compat_ready &&
        (g_c.energy == EM_COMPAT || (g_c.energy == EM_AUTO && !g_em_ready))) g_em_reason = "table";

    if (!g_notification) observe_missing_domains();
    else if (g_passive_enabled) po_clear(&g_passive, "guard");
}

#ifndef KTU_BACKLIGHT_ROOT
#define KTU_BACKLIGHT_ROOT "/sys/class/backlight"
#endif
#ifndef KTU_DRM_ROOT
#define KTU_DRM_ROOT "/sys/class/drm"
#endif

static int screen_is_on(void)
{
    g_screen_confirmed = 0;
    DIR *d = opendir(KTU_BACKLIGHT_ROOT);
    int readable = 0, lit = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            char path[256], buf[32], power_path[256], power[32];
            int n = snprintf(path, sizeof path, "%s/%s/brightness", KTU_BACKLIGHT_ROOT, e->d_name);
            if (n < 0 || (size_t)n >= sizeof path || read_all(path, buf, sizeof buf) != 0) continue;
            trim_value(buf);
            if (!buf[0] || buf[strspn(buf, "0123456789")]) continue;
            readable = 1;
            int panel_lit = strtoul(buf, NULL, 10) > 0;
            n = snprintf(power_path, sizeof power_path, "%s/%s/bl_power", KTU_BACKLIGHT_ROOT, e->d_name);
            if (n >= 0 && (size_t)n < sizeof power_path && read_all(power_path, power, sizeof power) == 0) {
                trim_value(power);
                if (strcmp(power, "0")) panel_lit = 0;
            }
            if (panel_lit) lit = 1;
        }
        closedir(d);
        if (readable) { g_screen_confirmed = 1; return lit; }
    }
    static const char *dpms[] = {KTU_DRM_ROOT "/card0-eDP-1/dpms", KTU_DRM_ROOT "/card0-DSI-1/dpms", NULL};
    for (int i = 0; dpms[i]; i++) {
        char buf[32];
        if (read_all(dpms[i], buf, sizeof buf) != 0) continue;
        trim_value(buf);
        if (!strcmp(buf, "On")) { g_screen_confirmed = 1; return 1; }
        if (!strcmp(buf, "Off") || !strcmp(buf, "Standby") || !strcmp(buf, "Suspend")) {
            g_screen_confirmed = 1;
            return 0;
        }
    }
    return 1;
}

static unsigned long hardware_floor(const struct policy *p)
{
    unsigned long table = p->navail ? p->avail[0] : 0;
    return p->guard.hw_min > table ? p->guard.hw_min : table;
}

/* Always re-sample limits. Only repeated *failed writes* are backed off. */
static int deny_cpu(struct policy *p, int e, const char *phase, unsigned long cur,
                    unsigned long next, unsigned long mn)
{
    long long now = now_ms();
    if (p->guard.error != e || now >= p->guard.retry_at) {
        static struct log_window logs[MAX_POL];
        if (log_event(&logs[p - g_pol], now))
            log_msg("CPU_GUARD policy%d phase=%s errno=%d cur=%lu request=%lu min=%lu hw=%lu owned=%d",
                    p->id, phase, e, cur, next, mn, hardware_floor(p), p->owns_cap);
    }
    p->note = CPU_IO;
    p->auto_count = 0;
    p->guard.reason = phase;
    p->guard.error = e;
    if (e == EACCES || e == EPERM || e == EROFS) {
        if (p->guard.retries < 6) ++p->guard.retries;
        p->guard.retry_at = now + (1000LL << p->guard.retries);
    }
    errno = e; return -1;
}

static void clear_denial(struct policy *p)
{
    p->guard.error = 0; p->guard.retries = 0; p->guard.retry_at = 0;
    p->guard.reason = NULL;
}

static int save_cap_journal(void)
{
    if (g_c.dry_run) return 0;
    if (!g_cap_journal_path[0] || !g_boot_id[0]) { errno = EINVAL; return -1; }
    char text[3200];
    size_t off = (size_t)snprintf(text, sizeof text, "KTU-CPU2 %s\n", g_boot_id);
    for (int i = 0; i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        if (!p->baseline_max) continue;
        int n = snprintf(text + off, sizeof text - off, "policy%d=%lu %lu %d %s %lu %lu\n",
                         p->id, p->baseline_max, p->owned_max, p->owns_cap,
                         p->yielded_context[0] ? p->yielded_context : "-",
                         p->pending_from, p->pending_target);
        if (n < 0 || (size_t)n >= sizeof text - off) return -1;
        off += (size_t)n;
    }
    return write_text(g_cap_journal_path, text);
}

static void load_cap_journal(void)
{
    if (!g_boot_id[0]) return;
    FILE *f = fopen(g_cap_journal_path, "r");
    if (!f) return;
    char line[512], header[90];
    snprintf(header, sizeof header, "KTU-CPU2 %s\n", g_boot_id);
    if (!fgets(line, sizeof line, f) || strcmp(line, header)) { fclose(f); return; }
    while (fgets(line, sizeof line, f)) {
        int id = -1, owns = 0;
        unsigned long base = 0, owned = 0, from = 0, target = 0;
        char ctx[160] = "";
        if (sscanf(line, "policy%d=%lu %lu %d %159s %lu %lu", &id, &base, &owned,
                   &owns, ctx, &from, &target) != 7 || !base ||
            (owns != 0 && (owns != 1 || !owned || owned >= base)) ||
            (!!from != !!target) || (target && (target > base || target == from))) continue;
        for (int i = 0; i < g_npol; ++i) if (g_pol[i].id == id) {
            struct policy *p = &g_pol[i];
            unsigned long cur = read_ul(p->max_path), hw = hardware_floor(p);
            /* Even a validly formatted old record must not turn the hardware
             * bottom into a limit we consider ours or try to raise. */
            if (base > 10000000UL || (owns && owned <= hw) || (target && target <= hw)) continue;
            if (!owns && !target && hw && base <= hw) {
                /* The ledger proves only a previous conflict, not ownership. */
                p->guard.at_bottom = 1;
                p->guard.previous_full = p->avail_max;
            }
            p->baseline_max = base;
            if (target || (owns && (!cur || cur == owned))) {
                p->owns_cap = owns;
                p->owned_max = owns ? owned : 0;
            } else if (cur) {
                p->baseline_max = cur;
            }
            p->pending_from = from;
            p->pending_target = target;
            p->pending_until = target ? now_ms() + 500 : 0;
            p->last_observed_max = target ? from : cur;
            if (strcmp(ctx, "-")) snprintf(p->yielded_context, sizeof p->yielded_context, "%s", ctx);
        }
    }
    fclose(f);
}

static void cpu_external(struct policy *p, unsigned long cur, const char *ctx)
{
    /* Logging is process-local: never use a log deadline to gate observation,
     * ownership changes or the on-disk ledger. Slots follow the discovered policies. */
    static struct { char ctx[160]; struct log_window window; } events[MAX_POL];
    size_t i = (size_t)(p - g_pol);
    int first = !events[i].ctx[0] || strcmp(events[i].ctx, ctx) || strcmp(p->yielded_context, ctx);
    if (first) {
        events[i].window = (struct log_window){0};
        snprintf(events[i].ctx, sizeof events[i].ctx, "%s", ctx);
    }
    unsigned n = log_event(&events[i].window, now_ms());
    if (first) log_msg("policy%d CPU 有效上限变化：%lu -> %lu（%s，来源未确认，已让步）", p->id, p->last_observed_max, cur, ctx);
    else if (n) log_msg("policy%d 外部上限变化 %u 次，当前 %lu kHz（%s）", p->id, n, cur, ctx);
    unsigned long floor = hardware_floor(p);
    if (floor && cur <= floor) {
        if (!p->guard.at_bottom) {
            /* A transient Boost ceiling may vanish before this foreground
             * returns. This is a detection threshold, never a write target. */
            p->guard.previous_full = p->baseline_max > floor && p->baseline_max < p->avail_max
                                   ? p->baseline_max : p->avail_max;
            log_msg("CPU_GUARD policy%d bottom=%lu prev=%lu hw=%lu scene=%s; observing only",
                    p->id, cur, p->last_observed_max, floor, g_scene_name);
        }
        p->guard.at_bottom = 1;
        p->guard.stable = 0;
    } else if (p->guard.at_bottom) {
        p->guard.stable = 0;
    }
    p->auto_count = 0;
    p->em_held = 0;
    p->owns_cap = 0;
    p->owned_max = 0;
    p->baseline_max = p->last_observed_max = cur;
    p->note = CPU_EXTERNAL;
    snprintf(p->yielded_context, sizeof p->yielded_context, "%s", ctx);
}

/* The write updates a frequency QoS request; the effective sysfs value can
 * lag until the cpufreq worker runs. An old value is neither ownership nor an
 * external rewrite. Hold intent until the exact target or a competing value. */
static int observe_cpu_request(struct policy *p, unsigned long cur, const char *ctx)
{
    if (!p->pending_target) return 1;
    if (!cur || cur == p->pending_from) {
        p->note = cur && now_ms() < p->pending_until ? CPU_SETTLING : CPU_IO;
        return 0;
    }
    unsigned long requested = p->pending_target, previous = p->pending_from;
    p->pending_target = p->pending_from = 0;
    p->pending_until = 0;
    if (cur == requested) {
        p->owns_cap = cur < p->baseline_max;
        p->owned_max = p->owns_cap ? cur : 0;
        p->last_observed_max = cur;
        p->note = CPU_NONE;
        static struct log_window writes[MAX_POL][2];
        if (g_log_stopping || log_event(&writes[p - g_pol][!!p->owns_cap], now_ms()))
            log_msg("policy%d %s scaling_max_freq %lu -> %lu（scene=%s，已回读）", p->id,
                    p->owns_cap ? "应用" : "恢复", previous, cur, g_scene_name);
    } else cpu_external(p, cur, ctx);
    (void)save_cap_journal();
    return 1;
}

static int confirm_cpu_request(struct policy *p, const char *ctx, int budget_ms)
{
    const long long deadline = now_ms() + budget_ms;
    do {
        if (observe_cpu_request(p, read_ul(p->max_path), ctx)) return 0;
        if (now_ms() >= deadline) break;
        const struct timespec delay = { .tv_nsec = 5000000L };
        nanosleep(&delay, NULL);
    } while (1);
    return -1;
}

static int set_cpu_limit(struct policy *p, unsigned long cur, unsigned long next, const char *ctx)
{
    if (g_c.dry_run) { p->note = CPU_NONE; return 0; }
    if (cur == next && !p->owns_cap) return 0;
    struct stat st;
    unsigned long mn = read_ul(p->min_path), hw = hardware_floor(p);
    if (!mn || !hw || next > 10000000UL || !cur)
        return deny_cpu(p, EINVAL, "invalid", cur, next, mn);
    if (next <= mn || next <= hw) {
        p->note = CPU_FLOOR; p->auto_count = 0; return -1;
    }
    if (lstat(p->max_path, &st) || !S_ISREG(st.st_mode))
        return deny_cpu(p, EINVAL, "node", cur, next, mn);
    const struct stat *saved = &p->guard.node;
    if (p->guard.have_id && (st.st_dev != saved->st_dev || st.st_ino != saved->st_ino)) {
        p->guard.node = st;
        clear_denial(p);
        cpu_external(p, cur, ctx);
        (void)save_cap_journal();
        return 0;
    }
    if (!p->guard.have_id || st.st_mode != saved->st_mode || st.st_uid != saved->st_uid ||
        st.st_gid != saved->st_gid || st.st_mtim.tv_sec != saved->st_mtim.tv_sec ||
        st.st_mtim.tv_nsec != saved->st_mtim.tv_nsec) clear_denial(p);
    p->guard.node = st; p->guard.have_id = 1;
    if (cur == next) {
        /* Inode matches and there is no value to change. A permission
         * change alone is not evidence that another writer took over. */
        return 0;
    }
    if (p->guard.retry_at > now_ms() && !g_log_stopping) {
        p->auto_count = 0; p->note = CPU_IO; return -1;
    }
    if (!(st.st_mode & 0222)) return deny_cpu(p, EACCES, "readonly", cur, next, mn);
    /* No O_TRUNC: opening a sysfs attribute must not modify the old value.
     * Verify the descriptor and live path before persisting a write intent. */
    int fd = open(p->max_path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return deny_cpu(p, errno, "open", cur, next, mn);
    struct stat opened;
    if (fstat(fd, &opened) || opened.st_dev != st.st_dev || opened.st_ino != st.st_ino ||
        opened.st_mode != st.st_mode || opened.st_uid != st.st_uid || opened.st_gid != st.st_gid) {
        close(fd);return deny_cpu(p, ESTALE, "changed", cur, next, mn);
    }
    p->pending_from = cur;
    p->pending_target = next;
    p->pending_until = now_ms() + 500;
    if (save_cap_journal() != 0) {
        int error = errno;
        close(fd);
        p->pending_from = p->pending_target = 0;
        p->pending_until = 0;
        return deny_cpu(p, error, "ledger", cur, next, mn);
    }
    unsigned long verified = read_ul(p->max_path), min = read_ul(p->min_path);
    struct stat present;
    int same = !lstat(p->max_path, &present) && present.st_dev == opened.st_dev &&
               present.st_ino == opened.st_ino && present.st_mode == opened.st_mode &&
               present.st_uid == opened.st_uid && present.st_gid == opened.st_gid;
    int error = !same ? ESTALE : !verified || !min ? EINVAL : 0;
    if (!error && verified == cur && min < next && write_ceiling_fd(fd, next) != 0) error = errno;
    close(fd);
    if (verified != cur || !min || min >= next || error) {
        p->pending_from = p->pending_target = 0;
        p->pending_until = 0;
        p->auto_count = 0;
        if (verified && verified != cur) cpu_external(p, verified, ctx);
        else if (min && min >= next) p->note = CPU_FLOOR;
        else (void)deny_cpu(p, error, same ? "write" : "changed", cur, next, min);
        (void)save_cap_journal();
        return p->note == CPU_EXTERNAL ? 0 : -1;
    }
    clear_denial(p);
    p->note = CPU_SETTLING;
    return confirm_cpu_request(p, ctx, 35);
}

static int release_cpu_policy(struct policy *p, const char *ctx, int wait_ms)
{
    if (p->pending_target && confirm_cpu_request(p, ctx, wait_ms) != 0) return -1;
    if (!p->owns_cap) return 0;
    unsigned long cur = read_ul(p->max_path);
    if (!cur) return -1;
    if (cur != p->owned_max) {
        cpu_external(p, cur, ctx);
        (void)save_cap_journal();
        return 0;
    }
    return set_cpu_limit(p, cur, p->baseline_max, ctx);
}

static int release_owned_caps(int wait_ms)
{
    if (g_c.dry_run) return 0;
    char ctx[160];
    current_context(ctx, sizeof ctx);
    int pending = 0;
    const long long until = now_ms() + wait_ms;
    for (int i = 0; i < g_npol; ++i) {
        long long time_left = until - now_ms();
        struct policy *p = &g_pol[i];
        int rc = release_cpu_policy(p, ctx, time_left > 0 ? (int)time_left : 0);
        time_left = until - now_ms();
        if (rc < 0 && p->pending_target && time_left > 0 &&
            confirm_cpu_request(p, ctx, (int)time_left) == 0)
            rc = release_cpu_policy(p, ctx, 0);
        if (rc < 0) pending = 1;
    }
    if (pending && wait_ms) log_msg("CPU 上限恢复未确认，保留账本");
    return pending ? -1 : 0;
}

static void current_context(char *out, size_t n)
{
    if (strlen(g_fg) < 126) {
        snprintf(out, n, "%s|%s|%u", g_fg[0] ? g_fg : "-", g_scene_name, g_config_generation);
    } else {
        /* Preserve short legacy contexts; long valid package names must not
         * truncate away scene and config generation from the ownership key. */
        unsigned long long hash = 14695981039346656037ULL;
        for (const unsigned char *p = (const unsigned char *)g_fg; *p; ++p) {
            hash ^= *p;
            hash *= 1099511628211ULL;
        }
        snprintf(out, n, "@%016llx|%s|%u", hash, g_scene_name, g_config_generation);
    }
}

static int exempt_scene(void)
{
    return !strcmp(g_scene_name, "game") || !strcmp(g_scene_name, "blacklist");
}

static int walt_node_present(void)
{
    struct stat st;
    return stat(KTU_WALT_CAP_NODE, &st) == 0 && S_ISREG(st.st_mode);
}

static void print_capabilities(void)
{
    printf("{\"walt_supported\":%s,\"gpu_supported\":%s}\n",
           walt_node_present() ? "true" : "false", gpu_cap_probe(&g_gpu_cap) == 0 ? "true" : "false");
}

static void init_gpu_cap(void)
{
    char journal[512];
    snprintf(journal, sizeof journal, "%s/powerd.gpu-ledger", g_c.module_dir);
    g_gpu_supported = gpu_cap_probe(&g_gpu_cap) == 0;
    if (!g_c.dry_run && g_gpu_supported)
        g_gpu_ready = gpu_cap_init(&g_gpu_cap, journal, g_boot_id) == 0;
    /* PLK110/SM8850: system Boost remains free to move Min. Do not map the
     * obsolete GPU_BOOST_CONTROL key to a patrol or a minimum write. */
    if (g_gpu_ready && g_dev_ok && !strcmp(g_dev.model, "PLK110") &&
        !strcmp(g_dev.soc, "SM8850") && gpu_cap_select_visible(&g_gpu_cap) < 0)
        g_gpu_ready = 0;
    if (g_gpu_supported)
        log_msg("GPU cap 后端=%s 可用频点=%zu 读写=%s Max=%s Boost=system", g_gpu_cap.backend,
                g_gpu_cap.frequency_count, g_gpu_ready ? "就绪" : "未启用",
                g_gpu_cap.clock_axis ? "max_gpuclk" : "standard");
}

/* Hold only a verified, owned cap from a real app, with a fixed expiry
 * measured from the last known frame. Repeated unknowns cannot renew it. */
static unsigned long gpu_gap_target(struct gpu_gap *gap, long long now, int enable,
                                    unsigned long global, unsigned long owned)
{
    gap->held = 0;
    if (!enable || !g_screen_on || !g_screen_confirmed || !g_c.scene_enabled ||
        !now || g_app_policies_failed || strcmp(g_scene_name, "unknown") ||
        g_fg[0] || !gap->hz || owned != gap->hz || !global || global <= gap->hz ||
        now < gap->last_ms || now - gap->last_ms >= GPU_GAP_MS) {
        *gap = (struct gpu_gap){0};
        return 0;
    }
    gap->held = 1;
    return gap->hz;
}

static void remember_gpu_cap(long long now, int enable)
{
    if (!enable || !now || !g_screen_on || !g_screen_confirmed || !g_c.scene_enabled ||
        !g_fg[0] || !g_scene_cap || g_app_policies_failed || !g_gpu_cap.owned_hz ||
        g_gpu_cap.owned_hz != g_gpu_cap.target_hz || strcmp(g_gpu_cap.state, "active")) return;
    g_gpu_gap = (struct gpu_gap){.last_ms = now, .hz = g_gpu_cap.owned_hz};
}

static int apply_gpu_cap(int live)
{
    if (!g_gpu_ready || g_c.dry_run) return 0;
    int enable = live && g_c.gpu_cap_enabled && !exempt_scene();
    /* Foreground unknown is not a game. Keep an existing independent GPU
     * ceiling; a transient boost/min floor is handled inside gpu_cap_update. */
    /* Retain yield across ordinary switches. App ceilings are percentages
     * of the frequency table, not of the global cap. The journal, not
     * the previous target, defines the upper restoration boundary. */
    char ctx[80];
    snprintf(ctx, sizeof ctx, "gpu|%d|%d|%d", g_c.limit_mode, enable, g_c.gpu_pct);
    long long now = boottime_ms();
    unsigned long hold = gpu_gap_target(&g_gpu_gap, now, enable,
                        gpu_cap_pct_opp(&g_gpu_cap, g_c.gpu_pct), g_gpu_cap.owned_hz);
    if (hold) {
        /* A gap alone must never write sysfs or create a claim. Read checks
         * ledger identity/ownership, independent node, floor and GMU again. */
        struct gpu_cap_reading r = gpu_cap_read(&g_gpu_cap);
        if (r.node_hz == hold && !strcmp(r.state, "active")) return 0;
        g_gpu_gap = (struct gpu_gap){0};
    }
    unsigned long hz = g_scene_cap ? g_scene_cap[4] : 0;
    int rc = hz ? gpu_cap_update_hz(&g_gpu_cap, enable, hz, ctx) :
                  gpu_cap_update(&g_gpu_cap, enable, effective_gpu_pct(), ctx);
    if (rc > 0) {
        struct gpu_cap_reading result = gpu_cap_read(&g_gpu_cap);
        log_msg("GPU max %s：%lu Hz（%s）GMU=%lu Hz", g_gpu_cap.owned_hz ? "已写回读" : "恢复",
                result.node_hz, g_gpu_cap.backend, result.gmu_hz);
    }
    if (rc < 0 && !live) log_msg("GPU 上限恢复未确认，保留账本");
    return rc < 0 ? -1 : 0;
}

static void init_walt_cap(void)
{
    char path[512];
    if (g_c.dry_run) return;
    snprintf(path, sizeof path, "%s/powerd.walt-ledger", g_c.module_dir);
    g_walt_cap_ready = walt_cap_init(&g_walt_cap, path, g_boot_id) == 0;
    if (!g_walt_cap_ready && g_c.walt_cap_enabled && walt_node_present())
        log_msg("WALT cap: 无法初始化恢复账本，跳过");
}

static int uses_walt_governor(const struct policy *p)
{
    char path[192], gov[32];
    snprintf(path, sizeof path, "%s/cpufreq/policy%d/scaling_governor", KTU_CPU_ROOT, p->id);
    if (read_all(path, gov, sizeof gov) != 0) return 0;
    trim_value(gov);
    return !strcmp(gov, "walt");
}

static unsigned int live_walt_target(const struct policy *p)
{
    /* Do not turn WALT into a second enforcer after cpufreq yields. Only
     * mirror an exact, confirmed, KTU-owned max; not the configured target. */
    if (!p->owns_cap || p->pending_target || p->note == CPU_IO) return 0;
    unsigned long max = read_ul(p->max_path), min = read_ul(p->min_path);
    if (!min || !hardware_floor(p) || max <= hardware_floor(p) || max <= min ||
        max != p->owned_max || max >= p->baseline_max || max > INT_MAX)
        return 0;
    return uses_walt_governor(p) ? (unsigned int)max : 0;
}

static int apply_walt_cap(int running)
{
    if (!g_walt_cap_ready || g_c.dry_run) return 0;
    char context[WALT_CAP_CONTEXT];
    current_context(context, sizeof context);
    unsigned int targets[MAX_POL] = {0};
    int any = 0;
    if (running && exempt_scene()) return 0;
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
    g_walt_update_failed = rc < 0;
    static struct log_window writes[2], release_errors;
    if (rc > 0 && (g_log_stopping || log_event(&writes[want != NULL], now)))
        log_msg("WALT high_perf cap: %s", want ? "同步上限" : "恢复原配置");
    if (rc < 0 && want) g_walt_retry_at = now + 10000;
    if (rc < 0 && !running && (g_log_stopping || log_event(&release_errors, now)))
        log_msg("WALT high_perf cap: 恢复未确认，保留账本");
    return rc < 0 ? -1 : 0;
}

static const char *walt_status(int live, int supported, unsigned int *active, const char **reason)
{
    *active = 0;
    *reason = "none";
    if (!supported) return "unsupported";
    if (!live) return "stopped";
    if (g_c.dry_run) return g_c.walt_cap_enabled ? "idle" : "disabled";
    unsigned int current[WALT_CAP_MAX];
    int n = walt_cap_read_live(KTU_WALT_CAP_NODE, current);
    if (n < 0 || !g_walt_cap_ready) { *reason = "node_io"; return "unavailable"; }
    if ((g_c.walt_cap_enabled && g_npol != n) || (g_walt_cap.count && g_walt_cap.count != n)) {
        *reason = "topology"; return "unavailable";
    }
    char context[WALT_CAP_CONTEXT];
    current_context(context, sizeof context);
    int yielded = 0, pending = 0;
    if (g_walt_cap.count == n) {
        yielded = !strcmp(g_walt_cap.context, context) && g_walt_cap.yielded != 0;
        for (int i = 0; i < n; ++i) {
            const struct walt_cap_slot *slot = &g_walt_cap.slot[i];
            if (slot->pending) pending = 1;
            if (slot->owned && current[i] == slot->owned) ++*active;
            else if (slot->owned && !slot->pending) yielded = 1;
        }
    }
    if (g_walt_update_failed) { *reason = "node_io"; return "unavailable"; }
    if (pending || (!g_c.walt_cap_enabled && *active)) return "pending";
    if (!g_c.walt_cap_enabled) return "disabled";
    if (*active) return "active";
    if (exempt_scene()) { *reason = "scene_exempt"; return "idle"; }
    if (yielded) { *reason = "node_external"; return "yielded"; }
    int notes = 0, capable = 0, gov = 0;
    for (int i = 0; i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        notes |= 1 << p->note;
        gov |= uses_walt_governor(p);
        capable |= live_walt_target(p) != 0;
    }
    if (capable && !g_walt_order_ready) { *reason = "topology"; return "unavailable"; }
    if (notes & (1 << CPU_SETTLING)) { *reason = "cpu_settling"; return "pending"; }
    if (notes & (1 << CPU_IO)) { *reason = "cpu_io"; return "unavailable"; }
    if (!gov) { *reason = "governor"; return "idle"; }
    if (notes & (1 << CPU_EXTERNAL)) { *reason = "cpu_external"; return "yielded"; }
    if (notes & (1 << CPU_FLOOR)) { *reason = "cpu_floor"; return "idle"; }
    if (notes & (1 << CPU_SUFFICIENT)) { *reason = "cpu_sufficient"; return "idle"; }
    /* A verified CPU ceiling can coexist with an already tighter WALT limit. */
    *reason = capable ? "walt_sufficient" : "no_cpu_cap";
    return "idle";
}

static void publish_device(void)
{
    if (!g_dev_ok) return;
    char path[512], block[1024], extra[128];
    device_info_block(&g_dev, block, sizeof block);
    snprintf(extra, sizeof extra, "walt_cap_node=%s\ngpu_cap_backend=%s\n",
             walt_node_present() ? "yes" : "no", g_gpu_supported ? g_gpu_cap.backend : "none");
    strncat(block, extra, sizeof block - strlen(block) - 1);
    snprintf(path, sizeof path, "%s/run", g_c.module_dir);
    mkdir_p(path);
    snprintf(path, sizeof path, "%s/run/device", g_c.module_dir);
    write_text(path, block);
}

static void log_device_compat(void)
{
    if (!g_dev_ok) return;
    char sum[512];
    int has_node = walt_node_present(), walt_gov = 0;
    for (int i = 0; i < g_npol; ++i) walt_gov |= uses_walt_governor(&g_pol[i]);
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
    g_writer_start = proc_start(getpid());
    if (!g_writer_start) { errno = EIO; return -1; }
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    snprintf(buf, sizeof buf, "%d %llu\n", (int)getpid(), g_writer_start);
    return write_text(path, buf);
}

static void clear_pid(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/powerd.lock/pid", g_c.module_dir);
    unlink(path);
}

static unsigned long read_frequency_sample(const char *path)
{
    char buf[64], *end;
    if (read_all(path, buf, sizeof buf) != 0 || buf[0] < '0' || buf[0] > '9') return 0;
    errno = 0;
    unsigned long v = strtoul(buf, &end, 10);
    if (errno || end == buf) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    return *end ? 0 : v;
}

static const char *cpu_cap_state(const struct policy *p, unsigned long max)
{
    if (!max) return "unavailable";
    if (exempt_scene()) return p->pending_target || (p->owns_cap && max == p->owned_max) ? "pending" : "idle";
    if (p->note == CPU_IO) return "unavailable";
    if (p->pending_target) return "pending";
    if (p->note == CPU_EXTERNAL || (p->owns_cap && max != p->owned_max)) return "yielded";
    if (p->note == CPU_FLOOR) return "floor";
    if (p->owns_cap && max == p->owned_max) return "active";
    if (p->note == CPU_SUFFICIENT) return "sufficient";
    return "idle";
}

struct gpu_health {
    long long since, elapsed, next_log;
    unsigned long target;
    unsigned long long samples, above;
    int pending, retry;
};
static struct gpu_health gpu_health;

static void record_gpu_health(struct gpu_health *h, const struct gpu_cap_reading *r,
                              const char *state, unsigned long target, long long now)
{
    /* Counts are daemon samples, not time-in-state or continuous monitoring. */
    if (target && r->current_hz) {
        ++h->samples;
        if (r->current_hz > target) ++h->above;
    }
    int waiting = !strcmp(state, "pending") || !strcmp(state, "floor");
    if (!h->pending || now < h->since || h->target != target) {
        h->since = now;
        h->next_log = now;
    }
    h->elapsed = now - h->since;
    h->target = target;
    h->pending = waiting;
    h->retry = waiting && !r->io_error && r->reason &&
        (!strcmp(r->reason, "floor_above") || !strcmp(r->reason, "floor_equal") ||
         !strcmp(r->reason, "gmu_settling") || !strcmp(r->reason, "clock_above"));
}

static void publish_fg(const char *state)
{
    char path[512], buf[6144];
    const int live = !strcmp(state, "running");
    const int game = live && !strcmp(g_scene_name, "game");
    const char *fg = live ? g_fg : "";
    const char *mode = g_c.limit_mode == LIMIT_OFF ? "off" :
                       g_c.limit_mode == LIMIT_SMART ? "smart" :
                       g_c.limit_mode == LIMIT_BASIC ? "basic" : "advanced";
    const char *status = game ? "game" : state;
    /* Only status and app_fg are heartbeats. Keep stable compatibility
     * files intact; repair external deletion/replacement on the next tick. */
    static struct { struct file_stamp stamp; char text[352]; } stable_files[2];
    for (int index = 0; index < 2; ++index) {
        snprintf(path, sizeof path, "%s/%s", g_c.module_dir, index ? "run/fg" : "state");
        if (!index) snprintf(buf, sizeof buf, "%s\n", live ? "running" : state);
        else snprintf(buf, sizeof buf, "%s\t%s\t%s\n", *fg ? fg : "-",
                      live && g_fg_src[0] ? g_fg_src : "-", game ? "game" : "normal");
        struct file_stamp current = source_stamp(path);
        if (current.ino && same_stamp(current, stable_files[index].stamp) &&
            !strcmp(buf, stable_files[index].text)) continue;
        if (write_text(path, buf) == 0) {
            stable_files[index].stamp = source_stamp(path);
            size_t len = strlen(buf);
            if (len < sizeof stable_files[index].text)
                memcpy(stable_files[index].text, buf, len + 1);
            else stable_files[index].text[0] = 0;
        }
    }
    snprintf(path, sizeof path, "%s/run/app_fg", g_c.module_dir);
    snprintf(buf, sizeof buf, "%ld %s %d\n", (long)time(NULL), *fg ? fg : "-", !g_screen_on);
    write_text(path, buf);
    snprintf(path, sizeof path, "%s/run/status", g_c.module_dir);
    unsigned int walt_active;
    const int walt_supported = walt_node_present();
    const char *reason;
    const char *walt = walt_status(live, walt_supported, &walt_active, &reason);
    struct gpu_cap_reading gr = gpu_cap_read(&g_gpu_cap);
    const char *gpu_state = gr.state;
    if (g_gpu_supported) {
        if (!g_gpu_ready) gpu_state = "unavailable";
        else if (strcmp(gr.state, "pending") && strcmp(gr.state, "unavailable")) {
            if (!live) gpu_state = "stopped";
            else if (strcmp(gr.state, "active")) {
                if (!g_c.gpu_cap_enabled) gpu_state = "disabled";
                else if (exempt_scene()) gpu_state = "idle";
            }
        }
    }
    if (!gpu_state) gpu_state = "unsupported";
    static struct backend_log walt_log;
    unsigned n_walt = live && walt_supported ? backend_log_event(&walt_log, walt, reason) : 0;
    if (n_walt) log_msg("WALT 状态=%s 原因=%s 生效簇=%u 场景=%s（合计 %u 次）",
                        walt, reason, walt_active, g_scene_name, n_walt);
    unsigned long opp = live && g_gpu_ready && !exempt_scene() && g_c.gpu_cap_enabled ?
                        g_gpu_cap.target_hz : 0;
    long long gpu_ms = boottime_ms();
    if (opp && !strcmp(gpu_state, "active")) remember_gpu_cap(gpu_ms, 1);
    else g_gpu_gap = (struct gpu_gap){0};
    record_gpu_health(&gpu_health, &gr, gpu_state, opp, gpu_ms);
    if (live && g_gpu_supported && (strcmp(g_gpu_last, gpu_state) ||
        (gpu_health.pending && gpu_ms >= gpu_health.next_log))) {
        snprintf(g_gpu_last, sizeof g_gpu_last, "%s", gpu_state);
        log_msg("GPU 状态=%s 原因=%s 目标=%lu Max=%lu 下限=%lu 温控聚合=%lu GMU=%lu 当前=%lu "
                "等待=%lldms errno=%d 场景=%s", gpu_state, gr.reason, opp, gr.node_hz,
                gr.min_hz, gr.thermal_hz, gr.gmu_hz, gr.current_hz,
                gpu_health.elapsed, gr.io_error, g_scene_name);
        gpu_health.next_log = gpu_ms + 5000;
    }
    if (!live) gr.current_hz = gr.cap_hz = 0;
    char gpu[32] = "";
    if (gr.current_hz) snprintf(gpu, sizeof gpu, "%lu MHz", gr.current_hz / 1000000UL);
    int smart_live = g_c.limit_mode == LIMIT_SMART && live;
    int smart_reduced = 0;
    for (int i = 0; smart_live && i < g_npol; ++i) smart_reduced += g_pol[i].smart_reduced;
    const int active = live && !exempt_scene();
    const int gpu_enabled = active && g_gpu_supported && g_c.gpu_cap_enabled;
    const unsigned long gpu_goal = gpu_enabled && g_scene_cap ? g_scene_cap[4] : 0;
    int custom = gpu_goal != 0;
    if (active && g_scene_cap) {
        for (int i = 0; i < g_npol; ++i)
            if (g_scene_cap[cluster_slot_for_index(i, g_npol)]) custom = 1;
    }
    int n = snprintf(buf, sizeof buf,
             "status_schema=2\ncore_version=" KTU_VERSION "\n"
             "writer_pid=%d\nwriter_start=%llu\nwriter_boot_id=%s\n"
             "sampled_at_boottime_ms=%lld\nsample_interval_sec=%d\n"
             "cap_scope=%s\ngpu_target_pct=%d\ngpu_target_hz=%lu\n"
             "state=%s\nfg=%s\nfg_src=%s\nscene=%s\nengine=bin\ngame_pkg=%s\nscreen=%s\nsoc=%s\n"
             "last_seen=%lld\nlimit_mode=%s\nwalt_cap_enabled=%d\nwalt_supported=%d\nwalt_state=%s\n"
             "walt_active_clusters=%u\nwalt_reason=%s\ngpu_result=%s\ngpu_supported=%d\ngpu_cap_enabled=%d\n"
             "gpu_pct=%d\ngpu_state=%s\ngpu_current_hz=%lu\ngpu_cap_hz=%lu\n"
             "smart_state=%s\nsmart_alpha=%d\nsmart_confidence=%d\nsmart_bucket=%d\n"
             "smart_cpu_pct=%d\nsmart_cpu_peak_pct=%d\nsmart_gpu_pct=%d\n"
             "smart_soc_mc=%d\nsmart_skin_mc=%d\nsmart_learning=%d\nsmart_reduced_policies=%d\n"
             "smart_cpu_weighted_pct=%d\nsmart_cpu_psi_pct=%d\nsmart_sample_ms=%lld\n",
             live && g_writer_start ? (int)getpid() : 0, live ? g_writer_start : 0,
             g_boot_id, live ? boottime_ms() : 0LL, poll_interval(),
             !active ? "none" : custom ? "scene" : g_app_scope ? "app" : "global",
             gpu_enabled && !gpu_goal && !g_gpu_gap.held ? effective_gpu_pct() : 0,
             gpu_goal ? gpu_goal : opp,
             status, fg, live ? g_fg_src : "", live ? g_scene_name : "", game ? g_game_pkg : "",
             g_screen_on ? "on" : "off", g_dev.soc, now_ms(), mode, g_c.walt_cap_enabled,
             walt_supported, walt, walt_active, reason, gpu, g_gpu_supported, g_c.gpu_cap_enabled,
             g_c.gpu_pct, gpu_state, gr.current_hz, gr.cap_hz,
             smart_live ? smart_state_name(g_smart_decision.state) : "inactive",
             smart_live ? g_smart_decision.alpha : 0,
             smart_live ? g_smart_decision.confidence : 0,
             smart_live ? g_smart_decision.bucket : -1,
             smart_live ? g_smart_sample.cpu_pct : -1, smart_live ? g_smart_sample.cpu_peak_pct : -1,
             smart_live ? g_smart_sample.gpu_pct : -1, smart_live ? g_smart_sample.soc_mc : -1,
             smart_live ? g_smart_sample.skin_mc : -1, smart_live && !g_c.smart_learning_off,
             smart_reduced, smart_live ? g_smart_sample.cpu_weighted_pct : -1,
             smart_live ? g_smart_sample.cpu_psi_pct : -1,
             smart_live ? (long long)g_smart_sample.ms : 0LL);
    if (n < 0 || (size_t)n >= sizeof buf) return;
    size_t used = (size_t)n;
    if (live && g_gpu_ready) {
        n = snprintf(buf + used, sizeof buf - used,
                     "gpu_opp_hz=%lu\ngpu_node_hz=%lu\ngpu_min_hz=%lu\ngpu_thermal_hz=%lu\n"
                     "gpu_gmu_hz=%lu\ngpu_reason=%s\ngpu_errno=%d\ngpu_gap_hold=%d\n"
                     "gpu_pending_ms=%lld\ngpu_samples=%llu\ngpu_above_target=%llu\n"
                     "gpu_axis=%s\ngpu_boost_policy=system\ngpu_power_limit_hz=%lu\n",
                     opp, gr.node_hz, gr.min_hz, gr.thermal_hz, gr.gmu_hz, gr.reason,
                     gr.io_error, g_gpu_gap.held, gpu_health.pending ? gpu_health.elapsed : 0LL,
                     gpu_health.samples, gpu_health.above,
                     g_gpu_cap.clock_axis ? "max_gpuclk" : !strcmp(g_gpu_cap.backend,"kgsl") ? "max_pwrlevel" : "max_freq",
                     g_gpu_cap.clock_axis ? gr.peer_hz : gr.node_hz);
        if (n < 0 || (size_t)n >= sizeof buf - used) return;
        used += (size_t)n;
    }
    int candidates = 0, selected = 0;
    unsigned long live_max[MAX_POL] = {0};
    int auto_streak = 0, auto_applied = 0;
    for (int i = 0; live && i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        live_max[i] = read_frequency_sample(p->max_path);
        if (!smart_live) continue;
        candidates += p->em_candidate != 0;
        selected += p->em_selected != 0;
        if (g_c.energy != EM_AUTO) continue;
        if (p->auto_count > auto_streak) auto_streak = p->auto_count;
        unsigned long picked = p->em_selected ? p->em_selected : p->compat_selected;
        if (picked && live_max[i] == picked && p->owns_cap && p->owned_max == picked &&
            !strcmp(cpu_cap_state(p, live_max[i]), "active")) ++auto_applied;
    }
    n = snprintf(buf + used, sizeof buf - used,
                 "em_mode=%s\nem_ready=%d\nem_candidates=%d\nem_selected=%d\n"
                 "em_auto_streak=%d\nem_auto_applied=%d\n",
                 smart_live ? em_mode_name(g_c.energy) : "off", smart_live ? g_em_ready : 0,
                 candidates, selected, auto_streak, auto_applied);
    if (n < 0 || (size_t)n >= sizeof buf - used) return;
    used += (size_t)n;
    const struct po_report *po = &g_passive.report;
    const char *reason_em = smart_live ? g_em_reason : "off";
    if (smart_live && g_c.energy == EM_AUTO) {
        if (auto_applied) reason_em = "verified";
        else if (selected || g_em_compat_selected) reason_em = "unconfirmed";
        else if (auto_streak == EM_AUTO_SAMPLES) reason_em = "blocked";
        else if (auto_streak) reason_em = "stabilizing";
        else if ((candidates || g_em_compat_candidates) && g_em_streak == 3) reason_em = "blocked";
    } else if (smart_live && (selected || g_em_compat_selected)) reason_em = "selected";
    else if (smart_live && (candidates || g_em_compat_candidates))
        reason_em = g_c.energy == EM_OBSERVE ? "observe" : "blocked";
    const int show_po = smart_live && g_passive_enabled && g_c.energy != EM_OFF;
    const long long age = show_po && g_passive.recent_ms > 0 ?
        boottime_ms() - g_passive.recent_ms : -1;
    const int recent = age >= 0 && age <= 300000 && g_passive.recent.windows > 0;
    const int progress = show_po && g_passive.first_ms && po->windows < 4;
    n = snprintf(buf + used, sizeof buf - used,
                 "em_reason=%s\nem_streak=%d\ncompat_ready=%d\ncompat_candidates=%d\ncompat_selected=%d\n"
                 "passive_elapsed_sec=%lld\npassive_samples=%d\npassive_recent_uw=%d\npassive_age_sec=%lld\n",
                 reason_em ? reason_em : "sampling", smart_live ? g_em_streak : 0,
                 smart_live ? g_em_compat_ready : 0, smart_live ? g_em_compat_candidates : 0,
                 smart_live ? g_em_compat_selected : 0,
                 progress ? (long long)(g_passive.previous_ms - g_passive.window_ms) / 1000 : 0LL,
                 progress ? g_passive.samples : 0, recent ? g_passive.recent.latest_uw : -1,
                 recent ? age / 1000 : -1LL);
    if (n < 0 || (size_t)n >= sizeof buf - used) return;
    used += (size_t)n;
    n = snprintf(buf + used, sizeof buf - used,
                 "passive_state=%s\npassive_windows=%d\npassive_system_uw=%d\n",
                 smart_live && po->state ? po->state : "off", smart_live ? po->windows : 0,
                 smart_live && po->windows ? po->latest_uw : -1);
    if (n < 0 || (size_t)n >= sizeof buf - used) return;
    used += (size_t)n;
    if (smart_live && po->state && !strcmp(po->state, "paired")) {
        n = snprintf(buf + used, sizeof buf - used, "passive_pair=%d %d %d %d %d\n",
                     po->policy, po->low_khz, po->high_khz, po->low_uw, po->high_uw);
        if (n < 0 || (size_t)n >= sizeof buf - used) return;
        used += (size_t)n;
    }
    for (int i = 0; live && i < g_npol; ++i) {
        const struct policy *p = &g_pol[i];
        n = snprintf(buf + used, sizeof buf - used, "em_abi_policy%d=%s\n", p->id,
                     smart_live ? em_abi_name(g_curves[i].abi) : "none");
        if (n < 0 || (size_t)n >= sizeof buf - used) return;
        used += (size_t)n;
        unsigned long current = read_frequency_sample(p->cur_path);
        unsigned long max = live_max[i];
        static struct log_window cpu_errors[MAX_POL];
        if (((p->note == CPU_IO && !p->guard.error && !exempt_scene()) || !max) && log_event(&cpu_errors[i], now_ms()))
            log_msg("policy%d CPU 上限读写或回读未确认（scene=%s，保留恢复账本）", p->id, g_scene_name);
        n = snprintf(buf + used, sizeof buf - used, "cpu_policy%d=%lu %lu %lu %s\n",
                     p->id, current, max, exempt_scene() ? 0UL : p->limit, cpu_cap_state(p, max));
        if (n < 0 || (size_t)n >= sizeof buf - used) return;
        used += (size_t)n;
        unsigned long configured = snap_limit(p, p->avail_max * (unsigned long)
                                                (pct_for_index(i, g_npol) > 0 ? pct_for_index(i, g_npol) : 1) / 100UL);
        n = snprintf(buf + used, sizeof buf - used,
                     "cpu_config_policy%d=%lu\nem_policy%d=%lu %lu\n",
                     p->id, configured, p->id, p->em_candidate, p->em_selected);
        if (n < 0 || (size_t)n >= sizeof buf - used) return;
        used += (size_t)n;
    }
    write_text(path, buf);
}

/* Watch containing directories: AtomicFile and API writes rename into place.
 * Never watch run/ (our heartbeat), shared storage or sysfs. No auxiliary
 * thread. Expiry/overflow/watch failure all fall back to a regular full tick. */
struct watch_state {
    int fd, module, hints;
    long long retry;
};
static void close_watch(struct watch_state *w)
{
    if (w->fd >= 0) close(w->fd);
    w->fd = w->module = w->hints = -1;
}

static void refresh_watch(struct watch_state *w)
{
    long long now = now_ms();
    if ((w->module >= 0 && w->hints >= 0) || now < w->retry) return;
    w->retry = now + 30000;
    if (w->fd < 0) w->fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (w->fd < 0) return;
    unsigned mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM |
                    IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_DONT_FOLLOW;
    if (w->module < 0) w->module = inotify_add_watch(w->fd, g_c.module_dir, mask);
    if (w->hints < 0) {
        char dir[] = KTU_FG_APP;
        char *end = strrchr(dir, '/');
        if (end) *end = 0;
        w->hints = inotify_add_watch(w->fd, end ? dir : ".", mask);
    }
    if (w->module < 0 && w->hints < 0) close_watch(w);
}

static const char *leaf(const char *s)
{
    const char *p = strrchr(s, '/');
    return p ? p + 1 : s;
}

enum { DIRTY_DATA = 1, DIRTY_HINT = 2 };
static int drain_watch(struct watch_state *w)
{
    char buf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
    int flags = 0;
    /* Bound work even if a writer floods the directory. */
    for (int batch = 0; batch < 4; ++batch) {
        ssize_t n = read(w->fd, buf, sizeof buf);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return flags;
        if (n <= 0) break;
        for (size_t pos = 0; pos + sizeof(struct inotify_event) <= (size_t)n;) {
            const struct inotify_event *ev = (const void *)(buf + pos);
            pos += sizeof *ev + ev->len;
            if (pos > (size_t)n || (ev->mask & (IN_IGNORED | IN_Q_OVERFLOW | IN_DELETE_SELF | IN_MOVE_SELF))) {
                close_watch(w);
                return DIRTY_DATA;
            }
            if (!ev->len || (ev->mask & IN_ISDIR)) continue;
            if (ev->wd == w->hints && !strcmp(ev->name, leaf(KTU_FG_APP))) flags |= DIRTY_HINT;
            if (ev->wd == w->module && (!strcmp(ev->name, leaf(g_c.config)) ||
                !strcmp(ev->name, "games.txt") || !strcmp(ev->name, "app_policies.tsv"))) flags |= DIRTY_DATA;
        }
    }
    close_watch(w);
    return DIRTY_DATA;
}

static int hint_changed(void)
{
    char pkg[512];
    int ok = !read_fresh_push(KTU_FG_APP, FG_PRIVATE_TTL_MS, pkg, sizeof pkg);
    int before = !strcmp(g_fg_src, "freqcap_accessibility");
    return ok != before || (ok && strcmp(pkg, g_fg));
}

static void wait_tick(struct watch_state *w, long long deadline, long long last_tick)
{
    int dirty = 0;
    while (!g_stop) {
        long long now = now_ms();
        if (now >= deadline) break;
        /* Coalesce notification bursts. Repeated identical private hints
         * must not emit a heartbeat, sample sensors, or postpone a tick. */
        if (dirty && now >= last_tick + 120) {
            if ((dirty & DIRTY_DATA) || hint_changed()) break;
            dirty = 0;
        }
        long long until = dirty && last_tick + 120 < deadline ? last_tick + 120 : deadline;
        struct pollfd p = {.fd = w->fd, .events = POLLIN};
        int rc = poll(&p, 1, (int)(until - now));
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0 || (p.revents & (POLLHUP | POLLERR | POLLNVAL))) {
            close_watch(w);
            struct timespec delay = {.tv_sec = (deadline - now)/1000, .tv_nsec = (deadline-now)%1000 * 1000000};
            while (!g_stop && nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
            break;
        }
        if (rc && (p.revents & POLLIN)) dirty |= drain_watch(w);
    }
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }
static void print_status(void)
{
    puts(running_daemon(NULL) ? "running" : "stopped");
}

static void apply_once(void)
{
    if (exempt_scene()) {
        for (int i = 0; i < g_npol; ++i) g_pol[i].guard.stable = 0;
        (void)apply_walt_cap(0);
        (void)release_owned_caps(0);
        return;
    }
    char ctx[160];
    current_context(ctx, sizeof ctx);
    for (int i = 0; i < g_npol; ++i) {
        struct policy *p = &g_pol[i];
        unsigned long cur = read_ul(p->max_path), mn = read_ul(p->min_path);
        p->note = CPU_NONE;
        if (!observe_cpu_request(p, cur, ctx)) { p->auto_count = 0; continue; }
        if (!cur || !mn) { p->guard.stable = 0; p->auto_count = 0; p->note = CPU_IO; continue; }
        if (!p->baseline_max) p->baseline_max = cur;
        if (!p->last_observed_max) p->last_observed_max = cur;
        if (cur != p->last_observed_max) {
            p->auto_count = 0;
            cpu_external(p, cur, ctx);
            (void)save_cap_journal();
            continue;
        }
        if (!p->owns_cap && !p->pending_target && hardware_floor(p) && cur <= hardware_floor(p)) {
            if (!p->guard.at_bottom) {
                p->guard.at_bottom = 1;
                p->guard.previous_full = p->avail_max;
                log_msg("CPU_GUARD policy%d bottom_at_start=%lu, no writes", p->id, cur);
            }
            p->guard.stable = 0; p->auto_count = 0; p->note = CPU_FLOOR; continue;
        }
        if (p->guard.at_bottom && cur > hardware_floor(p) && cur > mn &&
            p->guard.previous_full && cur >= p->guard.previous_full &&
            !p->owns_cap && !p->pending_target) {
            /* A previous external clamp reached the hardware bottom. After
             * it is gone, wait for two additional identical observations;
             * never raise an external cap or use the old floor as a target. */
            if (++p->guard.stable >= 2) {
                p->guard.at_bottom = 0;
                p->guard.previous_full = 0;
                p->guard.stable = 0;
                p->yielded_context[0] = 0;
                p->baseline_max = p->last_observed_max = cur;
                p->auto_count = 0;
                log_msg("CPU_GUARD policy%d recovered=%lu; regular policy re-evaluation", p->id, cur);
                (void)save_cap_journal();
            }
        } else p->guard.stable = 0;
        if (p->guard.at_bottom) {
            p->note = CPU_EXTERNAL; p->auto_count = 0; continue;
        }
        if (p->yielded_context[0] && !strcmp(p->yielded_context, ctx)) {
            p->auto_count = 0;
            p->note = CPU_EXTERNAL;
            continue;
        }
        p->yielded_context[0] = 0;
        /* A maximum chosen explicitly means no extra KTU ceiling. Restore
         * only an owned request, never raise a lower external cap. */
        if (g_scene_cap && g_scene_cap[cluster_slot_for_index(i, g_npol)] &&
            p->hardware_max && p->limit == p->hardware_max) {
            (void)release_cpu_policy(p, ctx, 0);
            continue;
        }
        unsigned long target = p->limit < p->baseline_max ? p->limit : p->baseline_max;
        /* The proposed lower OPP can hit the floor while the SMART ceiling
         * is still reachable. Veto that sample before publishing its streak. */
        if (p->auto_count && (p->auto_choice <= mn || p->auto_base != target ||
                              (!p->owns_cap && cur <= p->auto_choice))) p->auto_count = 0;
        if (p->smart_reduced && target <= mn) {
            /* An unreachable adaptive target must not release an owned cap.
             * Keep at least the ordinary scene limit when the floor allows it. */
            p->limit = p->scene_limit;
            p->smart_reduced = 0;
            target = p->limit < p->baseline_max ? p->limit : p->baseline_max;
            if (p->owns_cap && cur <= target) {
                p->note = CPU_FLOOR;
                continue;
            }
        }
        if (target <= mn) {
            /* Do not introduce a fixed frequency. If we held a ceiling,
             * restore it only after confirming we are still its owner. */
            if (release_cpu_policy(p, ctx, 0) == 0) p->note = CPU_FLOOR;
            continue;
        }
        /* Preserve 1411's floor path. A recommendation at or below the floor
         * must not cause the old, reachable SMART request to be discarded. */
        const int automatic = g_c.energy == EM_AUTO && p->auto_count == EM_AUTO_SAMPLES &&
                              p->auto_base == target && p->auto_choice > mn && p->auto_choice < target &&
                              (p->owns_cap || cur > p->auto_choice) &&
                              em_regular_verified(KTU_CPU_ROOT, p->id, p->avail, p->navail, p->avail_max);
        if ((g_c.energy == EM_APPLY || (automatic && p->auto_choice == p->em_candidate)) &&
            p->em_candidate > mn && p->em_candidate < target) {
            target = p->limit = p->em_selected = p->em_candidate;
            p->smart_reduced = 1;
        } else if ((g_c.energy == EM_COMPAT || (automatic && p->auto_choice == p->compat_candidate)) &&
                   g_curves[i].status != EM_READY &&
                   p->compat_candidate > mn && p->compat_candidate < target &&
                   p->compat_candidate == em_compat_suggest(p->avail, p->navail, target, SMART_LIGHT_IDLE) &&
                   em_regular_verified(KTU_CPU_ROOT, p->id, p->avail, p->navail, p->avail_max)) {
            target = p->limit = p->compat_selected = p->compat_candidate;
            ++g_em_compat_selected;
            p->smart_reduced = 1;
        }
        /* Hold is a veto on easing, never a request to write an old value.
         * observe_cpu_request and the external/floor checks above run first. */
        if (p->em_held && p->owns_cap && cur == p->owned_max && cur == p->em_held &&
            cur > mn && cur > hardware_floor(p) && cur <= target) {
            target = p->limit = cur;
            p->smart_reduced = 1;
        } else p->em_held = 0;
        if (!p->owns_cap && cur <= target) { p->note = CPU_SUFFICIENT; continue; }
        if (g_c.dry_run) {
            printf("dry-run policy%d scaling_max_freq %lu -> %lu scene=%s\n", p->id, cur, target, g_scene_name);
            fflush(stdout);
            continue;
        }
        (void)set_cpu_limit(p, cur, target, ctx);
    }
}

static void usage(void)
{
    printf("powerd - KTU core " VERSION "\n用法: powerd [--daemon|--stop|--restart|--status|--probe|--probe-detail|--device|--clusters|--energy-plan|--capabilities|--app-policies|--once] [--config PATH] [--dry-run] [--set KEY=VALUE]...\n    --device  识别当前机型并输出 KEY=VALUE（不启动守护）\n    --app-policies  只读输出有效应用分类（JSON）\n");
}

int main(int argc, char **argv)
{
    const char *mode="--daemon", *config=NULL; int once=0;
    memset(&g_c,0,sizeof g_c);
    g_c.interval_sec=3;g_c.pct_big=44;g_c.pct_mid2=50;g_c.pct_mid=48;g_c.pct_little=60;g_c.scene_enabled=0;g_c.walt_cap_enabled=1;g_c.gpu_pct=70;
    g_scene.static_pct=100;g_scene.camera_pct=80;g_scene.nav_pct=65;g_scene.reading_pct=45;g_scene.social_pct=55;g_scene.music_pct=40;g_scene.media_pct=60;
    snprintf(g_c.log_level,sizeof g_c.log_level,"info");
    /* Parse the preview separately: no fallthrough to the default daemon,
     * not even with conflicting lifecycle flags or a missing config path. */
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--energy", 8)) continue;
        if (i != 1 || strcmp(argv[i], "--energy-plan") ||
            !(argc == 2 || (argc == 4 && !strcmp(argv[2], "--config") && argv[3][0] != '-'))) return 2;
        if (argc == 4) load_conf(argv[3], &g_c);
        print_energy_plan();
        return ferror(stdout) ? 1 : 0;
    }
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"--daemon")||!strcmp(argv[i],"start"))mode="--daemon";
        else if(!strcmp(argv[i],"--stop")||!strcmp(argv[i],"stop"))mode="--stop";
        else if(!strcmp(argv[i],"--status")||!strcmp(argv[i],"status"))mode="--status";
        else if(!strcmp(argv[i],"--probe")||!strcmp(argv[i],"probe"))mode="--probe";
        else if(!strcmp(argv[i],"--probe-detail"))mode="--probe-detail";
        else if(!strcmp(argv[i],"--device")||!strcmp(argv[i],"device"))mode="--device";
        else if(!strcmp(argv[i],"--clusters"))mode="--clusters";
        else if(!strcmp(argv[i],"--app-policies"))mode="--app-policies";
        else if(!strcmp(argv[i],"--capabilities"))mode="--capabilities";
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
    snprintf(g_games_path, sizeof g_games_path, "%s/games.txt", g_c.module_dir);
    snprintf(g_app_policies_path, sizeof g_app_policies_path, "%s/app_policies.tsv", g_c.module_dir);
    if (!strcmp(mode, "--app-policies")) {
        if (app_policies_load(&g_app_policies, g_c.config, g_games_path, g_app_policies_path) != 0)
            return 1;
        app_policies_print(&g_app_policies);
        app_policies_free(&g_app_policies);
        return 0;
    }
    if (!strcmp(mode, "--status")) { print_status(); return 0; }
    if (!strcmp(mode, "--capabilities")) { print_capabilities(); return 0; }
    if (!strcmp(mode, "--clusters")) { load_conf(g_c.config, &g_c); print_clusters(); return 0; }
    if (!strcmp(mode, "--probe") || !strcmp(mode, "--probe-detail")) {
        struct daemon_ref ref;
        if (!running_daemon(&ref)) return 1;
        if (!strcmp(mode, "--probe-detail")) printf("%d %llu\n", (int)ref.pid, ref.start);
        else printf("%d\n", (int)ref.pid);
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
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd >= 0) { if (fd != STDERR_FILENO) { dup2(fd, STDERR_FILENO); close(fd); } }
    }
    g_dev_ok = device_info_read("", getenv("KTU_NO_GETPROP") ? 0 : 1, &g_dev) == 0;
    load_conf(g_c.config, &g_c);
    discover();
    { struct stat cs; if (stat(g_c.config, &cs) == 0) g_config_stamp = config_stamp(&cs); }
    snprintf(g_cap_journal_path, sizeof g_cap_journal_path, "%s/powerd.cap-ledger", g_c.module_dir);
    if (read_all("/proc/sys/kernel/random/boot_id", g_boot_id, sizeof g_boot_id) == 0)
        trim_value(g_boot_id);
    reload_app_policies(); load_cap_journal();
    smart_policy_reset(&g_smart);
    snprintf(g_smart_path, sizeof g_smart_path, "%s/run/smart-model", g_c.module_dir);
    char learned[SMART_MODEL_BUFFER];
    if (read_all(g_smart_path, learned, sizeof learned) == 0 && smart_model_decode(&g_smart, learned) != 0)
        log_msg("智能模型无效，使用中性初始状态");
    g_screen_on = screen_is_on();
    detect_foreground();
    /* The daemon's first due tick samples immediately. Do not also train or
     * seed /proc/stat a few milliseconds earlier during startup. */
    if (once || g_c.limit_mode != LIMIT_SMART) compute_limits();
    else (void)scene_pct();
    init_walt_cap(); init_gpu_cap();
    struct watch_state watch = {.fd = -1, .module = -1, .hints = -1};
    int rc = 0;
    if (stop_request || g_c.limit_mode == LIMIT_OFF || g_stop) goto stopped;
    if (!g_npol && !g_gpu_supported) { log_msg("未找到可用 CPU 或 GPU 限频节点"); rc = 1; goto stopped; }
    log_device_compat();
    publish_device();
    if (once) {
        apply_once(); apply_walt_cap(1); apply_gpu_cap(1); publish_fg("running");
        app_policies_free(&g_app_policies);
        daemon_unlock(); return 0;
    }
    if (publish_pid() != 0) { log_msg("无法发布守护 PID：%s", strerror(errno)); rc = 1; goto stopped; }
    g_watch_game_presence = 1;
    log_msg("守护已启动 mode=%s policies=%d interval=%ds fg=%s(%s) scene=%s", mode_name(g_c.limit_mode),
            g_npol, g_c.interval_sec, *g_fg ? g_fg : "-", *g_fg_src ? g_fg_src : "-", g_scene_name);
    long long next_check = 0, due = 0;
    while (!g_stop) {
        refresh_watch(&watch);
        long long began = now_ms();
        int early = began < due;
        int old_interval = poll_interval();
        struct stat st;
        if (stat(g_c.config, &st) == 0 && config_stamp(&st) != g_config_stamp) {
            g_config_stamp = config_stamp(&st);
            enum limit_mode old_mode = g_c.limit_mode;
            load_conf(g_c.config, &g_c);
            if (old_mode != g_c.limit_mode) {
                log_msg("模式切换 %s -> %s", mode_name(old_mode), mode_name(g_c.limit_mode));
                smart_policy_reset(&g_smart);
                memset(&g_smart_sampler, 0, sizeof g_smart_sampler);
                g_smart_sample = (struct smart_sample){0};
            }
            ++g_config_generation;
        }
        if (g_c.limit_mode == LIMIT_OFF || g_stop) break;
        g_screen_on = screen_is_on(); reload_app_policies(); detect_foreground();
        char previous_scene[sizeof g_scene_name];
        snprintf(previous_scene, sizeof previous_scene, "%s", g_scene_name);
        g_notification = early;
        compute_limits();
        if (strcmp(previous_scene, g_scene_name))
            log_msg("场景切换 %s -> %s (fg=%s)", previous_scene, g_scene_name, *g_fg ? g_fg : "-");
        static char logged_background_game[sizeof g_game_pkg];
        const char *background = *g_game_pkg && strcmp(g_game_pkg, g_fg) ? g_game_pkg : "";
        if (strcmp(logged_background_game, background)) {
            if (*background) log_msg("后台游戏维持豁免：%s（前台=%s）", background, *g_fg ? g_fg : "-");
            else if (*logged_background_game) log_msg("后台游戏豁免结束：%s（scene=%s）", logged_background_game, g_scene_name);
            snprintf(logged_background_game, sizeof logged_background_game, "%s", background);
        }
        apply_once(); apply_walt_cap(1); apply_gpu_cap(1); publish_fg("running");
        long long now = now_ms();
        if (now >= next_check) {
            next_check = now + 5000;
            if (*g_log_path && stat(g_log_path, &st) == 0 && st.st_size > 512 * 1024)
                rotate_log();
        }
        if (!early || old_interval != poll_interval())
            due = now + 1000LL * poll_interval();
        /* Do not defer expiration to a long poll, or postpone the normal
         * tick. Recheck transient floor/firmware latency only in a short
         * bounded window. Never hammer an I/O error or a disabled screen. */
        long long wake = due;
        if (g_gpu_gap.held) {
            long long left = g_gpu_gap.last_ms + GPU_GAP_MS - boottime_ms();
            if (left < 0) left = 0;
            if (now + left < wake) wake = now + left;
        }
        if (g_screen_on && g_screen_confirmed && gpu_health.pending &&
            gpu_health.target && gpu_health.retry && gpu_health.elapsed < 900) {
            long long retry = now + (gpu_health.elapsed < 200 ? 125 : 300);
            if (retry < wake) wake = retry;
        }
        wait_tick(&watch, wake, began);
    }
stopped:
    close_watch(&watch);
    g_log_stopping = 1;
    if (apply_walt_cap(0) != 0) rc = 1;
    if (apply_gpu_cap(0) != 0) rc = 1;
    if (release_owned_caps(400) != 0) rc = 1;
    log_msg("守护已停止，%s", rc ? "请检查前述错误及恢复账本" : "退出恢复流程完成（仅处理自持上限）");
    publish_fg("stopped"); clear_pid();
    app_policies_free(&g_app_policies);
    daemon_unlock();
    if (stop_request && rc == 0) puts("stopped");
    return rc;
}
