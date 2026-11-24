// fgd — 独立前台检测守护（root，无 App 依赖）
// 解析 dumpsys activity + window 几何，按“可见面积”选择真正占屏的应用，
#include <stdarg.h>
// 写 <模块>/run/app_fg：epoch pkg sleeping
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#define MODDIR   "/data/adb/modules/powerd_freqcap"
#define FG_PATH  MODDIR "/run/app_fg"
#define LOCK_DIR MODDIR "/run/fgd.lock"
#define PID_PATH MODDIR "/run/fgd.pid"
#define LOG_PATH MODDIR "/run/fgd.log"
#define BACKLIGHT "/sys/class/backlight/panel0-backlight/brightness"

#define MAXC 128
#define MAXR 128

typedef struct {
    char pkg[128];
    char act[160];
    int score;
    int pip;
    int display;
} Cand;

typedef struct {
    char pkg[128];
    double ratio;
} Ratio;

static Cand cands[MAXC];
static int nc = 0;
static Ratio ratios[MAXR];
static int nr = 0;
static char pinned[64][128];
static int npinned = 0;

static volatile sig_atomic_t stop_flag = 0;

static void on_signal(int sig) { (void)sig; stop_flag = 1; }

static void logmsg(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    struct stat st;
    if (stat(LOG_PATH, &st) == 0 && st.st_size > 128 * 1024) {
        char old[256];
        snprintf(old, sizeof(old), "%s.1", LOG_PATH);
        rename(LOG_PATH, old);
    }
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    fprintf(f, "[%02d:%02d:%02d] %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec, buf);
    fclose(f);
}

static int capture(const char *cmd, char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = 0;
    pclose(p);
    return (int)n;
}

static int capture_exec(char *const argv[], char *out, size_t cap) {
    if (!cap) return 0;
    out[0] = 0;
    int p[2];
    if (pipe(p) != 0) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, 2); close(dn); }
        close(p[0]); close(p[1]);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid < 0) { close(p[0]); close(p[1]); return 0; }
    close(p[1]);
    size_t n = 0;
    while (n < cap - 1) {
        ssize_t r = read(p[0], out + n, cap - 1 - n);
        if (r <= 0) break;
        n += (size_t)r;
    }
    out[n] = 0;
    close(p[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return (int)n;
}

static int display_size(int *dw, int *dh) {
    static time_t last = 0;
    static int w = 0, h = 0;
    time_t now = time(NULL);
    if (w > 0 && now - last < 60) { *dw = w; *dh = h; return 1; }
    char buf[512];
    capture("/system/bin/wm size 2>/dev/null", buf, sizeof(buf));
    char *p = strstr(buf, "Override size:");
    if (!p) p = strstr(buf, "Physical size:");
    if (p && sscanf(p, "%*[^:]: %dx%d", &w, &h) == 2) {
        last = now; *dw = w; *dh = h; return 1;
    }
    return 0;
}

static int is_pkg_char(int c) {
    return isalnum((unsigned char)c) || c == '_' || c == '.';
}

// 从 ActivityRecord/Window 行提取 "u0 pkg/act"
static int extract_pkg(const char *line, char *pkg, size_t pkgcap, char *act, size_t actcap) {
    const char *p = line;
    while ((p = strstr(p, "u")) != NULL) {
        if (p > line && p[-1] != ' ' && p[-1] != '\t') { p++; continue; }
        const char *q = p + 1;
        if (!isdigit((unsigned char)*q)) { p++; continue; }
        while (isdigit((unsigned char)*q)) q++;
        if (*q != ' ') { p++; continue; }
        while (*q == ' ') q++;
        const char *s = q;
        while (is_pkg_char(*q)) q++;
        if (*q != '/' || q == s) { p++; continue; }
        size_t n = (size_t)(q - s);
        if (n == 0 || n >= pkgcap) { p++; continue; }
        int dot = 0;
        for (size_t i = 0; i < n; i++) if (s[i] == '.') dot = 1;
        if (!dot) { p++; continue; }
        memcpy(pkg, s, n);
        pkg[n] = 0;
        q++;
        const char *a = q;
        while (*q && *q != ' ' && *q != '}' && *q != '\t') q++;
        n = (size_t)(q - a);
        if (n >= actcap) n = actcap - 1;
        memcpy(act, a, n);
        act[n] = 0;
        return 1;
    }
    return 0;
}

static void add_cand(const char *pkg, const char *act, int score, int pip, int display) {
    if (nc >= MAXC || !pkg[0]) return;
    for (int i = 0; i < nc; i++) {
        if (strcmp(cands[i].pkg, pkg) == 0 && cands[i].score >= score) return;
    }
    strncpy(cands[nc].pkg, pkg, sizeof(cands[nc].pkg) - 1);
    strncpy(cands[nc].act, act, sizeof(cands[nc].act) - 1);
    cands[nc].score = score;
    cands[nc].pip = pip;
    cands[nc].display = display;
    nc++;
}

static int is_pinned_pkg(const char *pkg) {
    for (int i = 0; i < npinned; i++) if (strcmp(pinned[i], pkg) == 0) return 1;
    return 0;
}

static void parse_activity(const char *buf) {
    int display_seen = 0, display = 0;
    char mode[32] = "";
    char pkg[128], act[160];
    char line[1024];
    const char *p = buf;
    while (*p) {
        size_t i = 0;
        while (*p && *p != '\n' && i < sizeof(line) - 1) line[i++] = *p++;
        line[i] = 0;
        if (*p == '\n') p++;

        const char *d = strstr(line, "Display");
        if (d && (d == line || isspace((unsigned char)d[-1])) && strchr(d, '#')) {
            const char *h = strchr(d, '#');
            display = atoi(h + 1);
            display_seen = 1;
            mode[0] = 0;
            continue;
        }
        if (display_seen && display != 0) continue;

        if (strstr(line, "Task{")) {
            const char *m = strstr(line, "mode=");
            if (m) {
                m += 5;
                size_t k = 0;
                while (m[k] && m[k] != ' ' && m[k] != '}' && k < sizeof(mode) - 1) {
                    mode[k] = m[k]; k++;
                }
                mode[k] = 0;
            } else mode[0] = 0;
            continue;
        }

        if (!extract_pkg(line, pkg, sizeof(pkg), act, sizeof(act))) continue;

        if (strstr(line, "topResumedActivity")) {
            add_cand(pkg, act, 100, 0, display);
        } else if (strstr(line, "mResumedActivity") || strstr(line, "ResumedActivity:")) {
            add_cand(pkg, act, 80, 0, display);
        } else if (strstr(line, "ActivityRecord{")) {
            int score = 60;
            int pip = 0;
            if (strcmp(mode, "fullscreen") == 0) score = 70;
            else if (strcmp(mode, "multi-window") == 0) score = 65;
            else if (strcmp(mode, "freeform") == 0) { score = 30; pip = 1; }
            else if (strcmp(mode, "pinned") == 0) { score = 20; pip = 1; }
            if (pip && npinned < 64) {
                strncpy(pinned[npinned], pkg, sizeof(pinned[npinned]) - 1);
                pinned[npinned][sizeof(pinned[npinned]) - 1] = 0;
                npinned++;
            }
            add_cand(pkg, act, score, pip, display);
        }
    }
}

static void parse_display(const char *buf, int *dw, int *dh, int *sleeping) {
    char line[2048];
    const char *p = buf;
    *sleeping = 0;
    while (*p) {
        size_t i = 0;
        while (*p && *p != '\n' && i < sizeof(line) - 1) line[i++] = *p++;
        line[i] = 0;
        if (*p == '\n') p++;
        int w, h;
        if (sscanf(line, " init=%dx%d", &w, &h) == 2 || strstr(line, "init=")) {
            const char *q = strstr(line, "init=");
            if (q && sscanf(q + 5, "%dx%d", &w, &h) == 2) { *dw = w; *dh = h; }
        }
        if (strstr(line, "mSleeping=true")) *sleeping = 1;
        const char *fp = strstr(line, "mFocusedApp=");
        const char *cp = strstr(line, "mCurrentFocus=");
        if (fp || cp) {
            char pkg[128], act[160];
            if (extract_pkg(line, pkg, sizeof(pkg), act, sizeof(act))) {
                add_cand(pkg, act, fp ? 110 : 120, 0, 0);
            }
        }
    }
}

static void parse_windows(const char *buf, int dw, int dh) {
    char line[2048];
    char pkg[128] = "", act[160] = "";
    int visible = 0, frame[4] = {0,0,0,0}, has_frame = 0;
    const char *p = buf;
    while (*p) {
        size_t i = 0;
        while (*p && *p != '\n' && i < sizeof(line) - 1) line[i++] = *p++;
        line[i] = 0;
        if (*p == '\n') p++;

        if (strstr(line, "Window #")) {
            // flush previous
            if (visible && has_frame && pkg[0] && dw > 0 && dh > 0) {
                int l = frame[0] < 0 ? 0 : frame[0];
                int t = frame[1] < 0 ? 0 : frame[1];
                int r = frame[2] > dw ? dw : frame[2];
                int b = frame[3] > dh ? dh : frame[3];
                if (r > l && b > t) {
                    double ratio = (double)(r - l) * (b - t) / ((double)dw * dh);
                    int found = -1;
                    for (int k = 0; k < nr; k++) if (strcmp(ratios[k].pkg, pkg) == 0) { found = k; break; }
                    if (found < 0) {
                        if (nr < MAXR) {
                            strncpy(ratios[nr].pkg, pkg, sizeof(ratios[nr].pkg) - 1);
                            ratios[nr].ratio = ratio;
                            nr++;
                        }
                    } else if (ratio > ratios[found].ratio) {
                        ratios[found].ratio = ratio;
                    }
                    int score = ratio >= 0.5 ? 85 : (ratio >= 0.25 ? 65 : (ratio >= 0.1 ? 40 : 20));
                    add_cand(pkg, act, score, 0, 0);
                }
            }
            pkg[0] = act[0] = 0;
            visible = 0;
            has_frame = 0;
            extract_pkg(line, pkg, sizeof(pkg), act, sizeof(act));
        } else if (strstr(line, "mViewVisibility=")) {
            visible = strstr(line, "0x0") != NULL;
        } else if (strstr(line, "isVisible=false") || strstr(line, "isOnScreen=false") ||
                   strstr(line, "mObscured=true")) {
            visible = 0;
        } else if (strstr(line, "Frames:")) {
            const char *f = strstr(line, "display=[");
            if (!f) f = strstr(line, "frame=[");
            if (f) {
                const char *q = strchr(f, '[');
                if (q && sscanf(q, "[%d,%d][%d,%d]", &frame[0], &frame[1], &frame[2], &frame[3]) == 4) {
                    has_frame = 1;
                }
            }
        }
    }
    // last window
    if (visible && has_frame && pkg[0] && dw > 0 && dh > 0) {
        int l = frame[0] < 0 ? 0 : frame[0];
        int t = frame[1] < 0 ? 0 : frame[1];
        int r = frame[2] > dw ? dw : frame[2];
        int b = frame[3] > dh ? dh : frame[3];
        if (r > l && b > t) {
            double ratio = (double)(r - l) * (b - t) / ((double)dw * dh);
            int found = -1;
            for (int k = 0; k < nr; k++) if (strcmp(ratios[k].pkg, pkg) == 0) { found = k; break; }
            if (found < 0 && nr < MAXR) {
                strncpy(ratios[nr].pkg, pkg, sizeof(ratios[nr].pkg) - 1);
                ratios[nr].ratio = ratio;
                nr++;
            } else if (found >= 0 && ratio > ratios[found].ratio) {
                ratios[found].ratio = ratio;
            }
            int score = ratio >= 0.5 ? 85 : (ratio >= 0.25 ? 65 : (ratio >= 0.1 ? 40 : 20));
            add_cand(pkg, act, score, 0, 0);
        }
    }
}

static double ratio_of(const char *pkg) {
    for (int i = 0; i < nr; i++) if (strcmp(ratios[i].pkg, pkg) == 0) return ratios[i].ratio;
    return -1.0;
}

static int choose(char *out, size_t cap) {
    int best = -1;
    double best_score = -1;
    for (int i = 0; i < nc; i++) {
        if (strcmp(cands[i].pkg, "android") == 0) continue;
        if (strcmp(cands[i].pkg, "com.android.systemui") == 0) continue;
        double score = cands[i].score;
        double r = ratio_of(cands[i].pkg);
        if (r >= 0) {
            double factor = r / 0.5;
            if (factor > 1.0) factor = 1.0;
            score *= factor;
            if (score < 1) score = 1;
        }
        if (score > best_score) { best_score = score; best = i; }
    }
    if (best < 0) return 0;
    strncpy(out, cands[best].pkg, cap - 1);
    out[cap - 1] = 0;
    return 1;
}

static int backlight_on(void) {
    FILE *f = fopen(BACKLIGHT, "r");
    if (!f) return 1;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    if (v < 0) return 1;
    return v > 0;
}

static void write_fg(const char *pkg, int sleeping) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", FG_PATH);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%ld %s %d\n", (long)time(NULL), pkg, sleeping ? 1 : 0);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename(tmp, FG_PATH);
}

static int detect_once(int write_it, int verbose) {
    static char winbuf[1024 * 1024];

    nc = 0; nr = 0; npinned = 0;
    // 一次 dumpsys window：焦点、mSleeping、所有窗口 Frame 都在同一份输出里
    char *argv[] = {"/system/bin/dumpsys", "-t", "2", "window", NULL};
    capture_exec(argv, winbuf, sizeof(winbuf));

    int dw = 0, dh = 0, sleeping = 0;
    display_size(&dw, &dh);
    parse_display(winbuf, &dw, &dh, &sleeping);
    parse_windows(winbuf, dw, dh);

    char pkg[128] = "";
    int ok = choose(pkg, sizeof(pkg));
    if (ok && verbose) printf("%s\n", pkg);
    if (ok && write_it) write_fg(pkg, sleeping);
    return ok;
}

int main(int argc, char **argv) {
    int once = (argc > 1 && strcmp(argv[1], "--once") == 0);
    int verbose = once || (argc > 1 && strcmp(argv[1], "-v") == 0);

    if (!once) {
        if (mkdir(LOCK_DIR, 0700) != 0) {
            if (errno == EEXIST) {
                FILE *f = fopen(PID_PATH, "r");
                long pid = 0;
                if (f) { if (fscanf(f, "%ld", &pid) != 1) pid = 0; fclose(f); }
                if (pid > 1 && kill((pid_t)pid, 0) == 0) return 0;
                rmdir(LOCK_DIR);
                if (mkdir(LOCK_DIR, 0700) != 0) return 0;
            } else return 0;
        }
        FILE *f = fopen(PID_PATH, "w");
        if (f) { fprintf(f, "%ld\n", (long)getpid()); fclose(f); }
        signal(SIGTERM, on_signal);
        signal(SIGINT, on_signal);
        signal(SIGHUP, on_signal);
        logmsg("fgd start pid=%ld", (long)getpid());
    }

    if (once) {
        detect_once(1, verbose);
        return 0;
    }

    while (!stop_flag) {
        int on = backlight_on();
        if (on) {
            detect_once(1, verbose);
            struct timespec ts = {0, 500 * 1000 * 1000L};
            nanosleep(&ts, NULL);
        } else {
            struct timespec ts = {3, 0};
            nanosleep(&ts, NULL);
        }
    }
    logmsg("fgd stop");
    unlink(PID_PATH);
    rmdir(LOCK_DIR);
    return 0;
}
