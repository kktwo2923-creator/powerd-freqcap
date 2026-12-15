/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "device_info.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static void set_first(char *dst, size_t n, const char *v)
{
    if (n && !dst[0] && v && *v) {
        size_t len = strnlen(v, n - 1);
        memcpy(dst, v, len);
        dst[len] = 0;
    }
}

static void set_force(char *dst, size_t n, const char *v)
{
    if (v && *v) snprintf(dst, n, "%s", v);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ' || s[n-1] == '\t'))
        s[--n] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

/* Property precedence is deliberate: oplus market names are more specific
 * than the generic ro.product.marketname, regardless of file order. */
static void apply_prop(struct device_info *d, const char *k, const char *v, int force)
{
    if (!k || !v || !*k || !*v) return;
    if (!strcmp(k, "ro.product.model")) set_first(d->model, sizeof d->model, v);
    else if (!strcmp(k, "ro.product.device")) set_first(d->device, sizeof d->device, v);
    else if (!strcmp(k, "ro.build.product")) set_first(d->build_product, sizeof d->build_product, v);
    else if (!strcmp(k, "ro.product.brand")) set_first(d->brand, sizeof d->brand, v);
    else if (!strcmp(k, "ro.product.manufacturer")) set_first(d->manufacturer, sizeof d->manufacturer, v);
    else if (!strcmp(k, "ro.product.board")) set_first(d->board, sizeof d->board, v);
    else if (!strcmp(k, "ro.board.platform")) set_first(d->platform, sizeof d->platform, v);
    else if (!strcmp(k, "ro.soc.model")) set_first(d->soc, sizeof d->soc, v);
    else if (!strcmp(k, "ro.soc.manufacturer")) set_first(d->soc_vendor, sizeof d->soc_vendor, v);
    else if (!strcmp(k, "ro.chipname")) set_first(d->soc, sizeof d->soc, v);
    else if (!strcmp(k, "ro.hardware")) set_first(d->hardware, sizeof d->hardware, v);
    else if (!strcmp(k, "ro.build.version.release")) set_first(d->android, sizeof d->android, v);
    else if (!strcmp(k, "ro.build.version.sdk")) set_first(d->sdk, sizeof d->sdk, v);
    else if (!strcmp(k, "ro.build.display.id")) set_first(d->build, sizeof d->build, v);
    else if (!strcmp(k, "ro.vendor.oplus.market.name") || !strcmp(k, "ro.oplus.market.name")) {
        if (force) set_force(d->market, sizeof d->market, v);
        else set_first(d->market, sizeof d->market, v);
    }
    else if (!strcmp(k, "ro.product.marketname")) set_first(d->market, sizeof d->market, v);
}

static int parse_prop_file(struct device_info *d, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[4096];
    int got = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\n' || !*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        trim(s);
        trim(v);
        if (*s) { apply_prop(d, s, v, 0); got = 1; }
    }
    fclose(f);
    return got ? 0 : -1;
}

static void load_build_props(struct device_info *d, const char *root)
{
    static const char *files[] = {
        "/system/build.prop",
        "/system/etc/build.prop",
        "/system/etc/prop.default",
        "/vendor/build.prop",
        "/vendor/etc/build.prop",
        "/odm/build.prop",
        "/odm/etc/build.prop",
        "/product/build.prop",
        "/product/etc/build.prop",
        "/system_ext/build.prop",
        "/my_product/build.prop",
        "/my_stock/build.prop",
        NULL
    };
    char path[512];
    for (int i = 0; files[i]; i++) {
        snprintf(path, sizeof path, "%s%s", root, files[i]);
        if (parse_prop_file(d, path) == 0)
            set_first(d->source, sizeof d->source, "build.prop");
    }
}

static void load_sysfs_soc(struct device_info *d, const char *root)
{
    char path[512], buf[128];
    snprintf(path, sizeof path, "%s/sys/devices/soc0/family", root);
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(buf, sizeof buf, f)) { trim(buf); set_first(d->soc_family, sizeof d->soc_family, buf); }
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/sys/devices/soc0/machine", root);
    f = fopen(path, "r");
    if (f) {
        if (fgets(buf, sizeof buf, f)) { trim(buf); set_first(d->soc, sizeof d->soc, buf); }
        fclose(f);
    }
}

static void load_cmdline(struct device_info *d, const char *root)
{
    char path[512], buf[2048];
    snprintf(path, sizeof path, "%s/proc/cmdline", root);
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(buf, sizeof buf, f)) { fclose(f); return; }
    fclose(f);
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t\n", &save); tok; tok = strtok_r(NULL, " \t\n", &save)) {
        if (!strncmp(tok, "androidboot.hardware=", 21))
            set_first(d->hardware, sizeof d->hardware, tok + 21);
        else if (!strncmp(tok, "androidboot.project=", 20))
            set_first(d->platform, sizeof d->platform, tok + 20);
    }
}

/* /system/bin/getprop is the authoritative source: vendor prop files are
 * split across partitions and some keys only exist in the runtime store. */
static int load_getprop(struct device_info *d)
{
    int fds[2] = {-1, -1};
    pid_t pid = -1;
    FILE *fp = NULL;
    /* Offline dump support: useful in tests and where exec of getprop is denied. */
    const char *dump = getenv("KTU_GETPROP_DUMP");
    if (dump && *dump) {
        fp = fopen(dump, "r");
        if (!fp) return -1;
    } else {
        if (pipe(fds) != 0) return -1;
        pid = fork();
        if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
        if (pid == 0) {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[0]);
            close(fds[1]);
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) { dup2(dn, STDERR_FILENO); close(dn); }
            execl("/system/bin/getprop", "getprop", (char *)NULL);
            _exit(127);
        }
        close(fds[1]);
        fp = fdopen(fds[0], "r");
        if (!fp) close(fds[0]);
    }

    int got = 0;
    if (fp) {
        char line[1024];
        while (fgets(line, sizeof line, fp)) {
            char *k = line;
            while (*k == ' ' || *k == '\t') k++;
            if (*k != '[') continue;
            char *ke = strchr(k + 1, ']');
            if (!ke || ke[1] != ':' || ke[2] != ' ' || ke[3] != '[') continue;
            *ke = 0;
            char *v = ke + 4;
            char *ve = strrchr(v, ']');
            if (!ve) continue;
            *ve = 0;
            apply_prop(d, k + 1, v, 1);
            got = 1;
        }
        fclose(fp);
    }
    if (pid > 0) { int st = 0; waitpid(pid, &st, 0); }
    if (got) set_force(d->source, sizeof d->source, "getprop");
    return got ? 0 : -1;
}

int device_info_read(const char *root, int use_getprop, struct device_info *di)
{
    if (!di) return -1;
    memset(di, 0, sizeof *di);
    if (!root) root = "";
    if (use_getprop) load_getprop(di);
    load_build_props(di, root);
    load_sysfs_soc(di, root);
    load_cmdline(di, root);
    if (!di->device[0]) set_first(di->device, sizeof di->device, di->build_product);
    if (!di->board[0]) set_first(di->board, sizeof di->board, di->platform);
    if (!di->soc[0]) set_first(di->soc, sizeof di->soc, di->platform);
    if (!di->source[0]) set_force(di->source, sizeof di->source, "none");
    return (di->model[0] || di->device[0] || di->soc[0]) ? 0 : -1;
}

static const char *show(const char *s) { return s && *s ? s : "-"; }

void device_info_summary(const struct device_info *di, char *out, size_t n)
{
    if (!di || !out || !n) return;
    snprintf(out, n,
             "model=%s market=%s device=%s brand=%s soc=%s soc_vendor=%s platform=%s board=%s android=%s sdk=%s build=%s source=%s",
             show(di->model), show(di->market), show(di->device), show(di->brand),
             show(di->soc), show(di->soc_vendor), show(di->platform), show(di->board),
             show(di->android), show(di->sdk), show(di->build), show(di->source));
}

void device_info_block(const struct device_info *di, char *out, size_t n)
{
    if (!di || !out || !n) return;
    snprintf(out, n,
             "model=%s\n"
             "market=%s\n"
             "device=%s\n"
             "brand=%s\n"
             "manufacturer=%s\n"
             "soc=%s\n"
             "soc_vendor=%s\n"
             "soc_family=%s\n"
             "platform=%s\n"
             "board=%s\n"
             "hardware=%s\n"
             "android=%s\n"
             "sdk=%s\n"
             "build=%s\n"
             "source=%s\n",
             show(di->model), show(di->market), show(di->device), show(di->brand),
             show(di->manufacturer), show(di->soc), show(di->soc_vendor),
             show(di->soc_family), show(di->platform), show(di->board),
             show(di->hardware), show(di->android), show(di->sdk), show(di->build),
             show(di->source));
}
