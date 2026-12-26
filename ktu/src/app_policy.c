/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "app_policy.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_PACKAGE 255U
#define MAX_ROWS 32768U
#define MAX_FILE_SIZE (2 * 1024 * 1024)

/* Stable pointers through vector growth and qsort. The pool belongs to a
 * single snapshot, including rows subsequently masked by an override. */
struct policy_strings {
    struct policy_strings *prev;
    size_t used;
    char data[4000];
};
struct app_policy_entry {
    const char *pkg;
    unsigned short order;
    unsigned char strategy, rank;
};
_Static_assert(MAX_ROWS <= 65536 && APP_STRATEGY_COUNT <= 256, "entry fields");

static const char *const names[APP_STRATEGY_COUNT] = {
    "default", "game", "media", "music", "social", "reading", "navigation", "camera", "blacklist"
};
static const char *const keys[APP_STRATEGY_COUNT] = {
    [APP_MEDIA] = "SCENE_MEDIA_PKGS", [APP_MUSIC] = "SCENE_MUSIC_PKGS",
    [APP_SOCIAL] = "SCENE_SOCIAL_PKGS", [APP_READING] = "SCENE_READING_PKGS",
    [APP_NAVIGATION] = "SCENE_NAV_PKGS", [APP_CAMERA] = "SCENE_CAMERA_PKGS"
};

static int letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int valid_package(const char *s)
{
    if (!strcmp(s, "android")) return 1;
    if (strlen(s) > MAX_PACKAGE || !strchr(s, '.')) return 0;
    for (;;) {
        if (!letter(*s++)) return 0;
        while (letter(*s) || (*s >= '0' && *s <= '9') || *s == '_') ++s;
        if (!*s) return 1;
        if (*s++ != '.') return 0;
    }
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = '\0';
    return s;
}

static void comment(char *s)
{
    char *p = strchr(s, '#');
    if (p) *p = '\0';
}

static int append(struct app_policies *p, const char *pkg, enum app_strategy s, int explicit)
{
    if (!valid_package(pkg)) return explicit ? -1 : 0;
    if (p->count == MAX_ROWS) { errno = E2BIG; return -1; }
    if (p->count == p->capacity) {
        size_t next = p->capacity ? 2 * p->capacity : 64;
        struct app_policy_entry *more = realloc(p->entries, next * sizeof *more);
        if (!more) return -1;
        p->entries = more;
        p->capacity = next;
    }
    size_t bytes = strlen(pkg) + 1;
    struct policy_strings *pool = p->strings;
    if (!pool || bytes > sizeof pool->data - pool->used) {
        pool = malloc(sizeof *pool);
        if (!pool) return -1;
        pool->prev = p->strings;
        pool->used = 0;
        p->strings = pool;
    }
    struct app_policy_entry *e = &p->entries[p->count];
    e->pkg = memcpy(pool->data + pool->used, pkg, bytes);
    pool->used += bytes;
    e->strategy = s;
    e->rank = explicit ? 0 : (unsigned int)s;
    e->order = p->count++;
    return 0;
}

static int optional_file(const char *path, FILE **out)
{
    *out = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > MAX_FILE_SIZE ||
        !(*out = fdopen(fd, "r"))) {
        close(fd);
        return -1;
    }
    return 0;
}

static int load_conf(struct app_policies *p, FILE *f)
{
    if (!f) return 0;
    char *values[APP_STRATEGY_COUNT] = {0}, *line = NULL;
    size_t n = 0;
    ssize_t len;
    int rc = 0;
    while ((len = getline(&line, &n, f)) >= 0) {
        if (memchr(line, '\0', (size_t)len)) { rc = -1; break; }
        comment(line);
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim(line), *v = trim(eq + 1);
        size_t end = strlen(v);
        if (end >= 2 && (*v == '\'' || *v == '"') && v[end - 1] == *v) {
            v[end - 1] = '\0';
            ++v;
        }
        for (int i = APP_MEDIA; i < APP_STRATEGY_COUNT; ++i) {
            if (!keys[i] || strcmp(key, keys[i])) continue;
            free(values[i]);
            values[i] = strdup(v);
            if (!values[i]) rc = -1;
            break;
        }
        if (rc) break;
    }
    if (ferror(f) || !feof(f)) rc = -1;
    for (int i = APP_MEDIA; i < APP_STRATEGY_COUNT; ++i) {
        char *save = NULL;
        if (!rc && values[i]) {
            for (char *pkg = strtok_r(values[i], ",; \t\r\n", &save); pkg;
                 pkg = strtok_r(NULL, ",; \t\r\n", &save)) {
                if (append(p, pkg, (enum app_strategy)i, 0) != 0) { rc = -1; break; }
            }
        }
        free(values[i]);
    }
    free(line);
    return rc;
}

static int load_rows(struct app_policies *p, FILE *f, int overrides)
{
    if (!f) return 0;
    char *line = NULL;
    size_t n = 0;
    ssize_t len;
    int rc = 0;
    while ((len = getline(&line, &n, f)) >= 0) {
        if (memchr(line, '\0', (size_t)len)) { rc = -1; break; }
        comment(line);
        char *pkg = trim(line);
        if (!*pkg) continue;
        enum app_strategy strategy = APP_GAME;
        if (overrides) {
            char *key = strchr(pkg, '\t');
            if (!key) { rc = -1; break; }
            *key++ = '\0';
            key = trim(key);
            for (strategy = APP_DEFAULT; strategy < APP_STRATEGY_COUNT; ++strategy)
                if (!strcmp(key, names[strategy])) break;
            if (strategy == APP_STRATEGY_COUNT) { rc = -1; break; }
        }
        if (append(p, pkg, strategy, overrides) != 0) { rc = -1; break; }
    }
    if (ferror(f) || !feof(f)) rc = -1;
    free(line);
    return rc;
}

static int compare(const void *left, const void *right)
{
    const struct app_policy_entry *a = left, *b = right;
    int pkgs = strcmp(a->pkg, b->pkg);
    if (pkgs) return pkgs;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    return (a->order < b->order) - (a->order > b->order);
}

void app_policies_free(struct app_policies *p)
{
    free(p->entries);
    while (p->strings) {
        struct policy_strings *pool = p->strings;
        p->strings = pool->prev;
        free(pool);
    }
    *p = (struct app_policies){0};
}

int app_policies_load(struct app_policies *p, const char *conf, const char *games, const char *overrides)
{
    FILE *cf = NULL, *gf = NULL, *of = NULL;
    struct app_policies next = {0};
    int rc = optional_file(conf, &cf) || optional_file(games, &gf) || optional_file(overrides, &of) ||
             load_conf(&next, cf) || load_rows(&next, gf, 0) || load_rows(&next, of, 1);
    if (cf) fclose(cf);
    if (gf) fclose(gf);
    if (of) fclose(of);
    if (rc) { app_policies_free(&next); return -1; }
    if (next.count > 1) qsort(next.entries, next.count, sizeof *next.entries, compare);
    size_t unique = 0;
    for (size_t i = 0; i < next.count; ++i) {
        if (unique && !strcmp(next.entries[unique - 1].pkg, next.entries[i].pkg)) continue;
        if (unique != i) next.entries[unique] = next.entries[i];
        next.game_count += next.entries[unique].strategy == APP_GAME;
        ++unique;
    }
    next.count = unique;
    app_policies_free(p);
    *p = next;
    return 0;
}

enum app_strategy app_policies_find(const struct app_policies *p, const char *pkg)
{
    size_t lo = 0, hi = p->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int result = strcmp(pkg, p->entries[mid].pkg);
        if (!result) return p->entries[mid].strategy;
        if (result < 0) hi = mid;
        else lo = mid + 1;
    }
    return APP_DEFAULT;
}

void app_policies_print(const struct app_policies *p)
{
    const char *sep = "";
    fputs("{\"supports_blacklist\":true,\"policies\":{", stdout);
    for (size_t i = 0; i < p->count; ++i) {
        const struct app_policy_entry *e = &p->entries[i];
        if (e->strategy == APP_DEFAULT) continue;
        /* Package names and strategy keys are already validated ASCII. */
        printf("%s\"%s\":\"%s\"", sep, e->pkg, names[e->strategy]);
        sep = ",";
    }
    puts("}}");
}
