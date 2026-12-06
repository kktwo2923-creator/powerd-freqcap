/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "walt_cap.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Do not accept a partial vector: some WALT kernels expect every slot in
 * the same syscall and do not initialize the missing entries. */
static int read_text(const char *path, char *text, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    size_t used = 0;
    ssize_t n;
    do {
        n = read(fd, text + used, size - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    } while (used < size);
    int error = errno;
    close(fd);
    if (n < 0) { errno = error; return -1; }
    if (used == size || memchr(text, '\0', used)) { errno = EINVAL; return -1; }
    text[used] = '\0';
    return 0;
}

static int parse_uint(const char **text, unsigned int max, unsigned int *value)
{
    const char *p = *text;
    if (!isdigit((unsigned char)*p)) return 0;
    char *end;
    errno = 0;
    unsigned long n = strtoul(p, &end, 10);
    if (errno || n > max) return 0;
    *text = end;
    *value = (unsigned int)n;
    return 1;
}

static int vector_parse(const char *text, unsigned int *value)
{
    int n = 0;
    while (isspace((unsigned char)*text)) text++;
    while (*text) {
        if (n >= WALT_CAP_MAX || !parse_uint(&text, INT_MAX, &value[n])) return -1;
        n++;
        if (*text && !isspace((unsigned char)*text)) return -1;
        while (isspace((unsigned char)*text)) text++;
    }
    return n;
}

static int vector_read(const char *path, unsigned int *value)
{
    char text[256];
    return read_text(path, text, sizeof text) == 0 ? vector_parse(text, value) : -1;
}

int walt_cap_read_live(const char *node, unsigned int values[WALT_CAP_MAX])
{
    char text[256];
    if (read_text(node, text, sizeof text) != 0) return -1;
    int n = vector_parse(text, values);
    if (n > 0) return n;
    errno = EINVAL;
    return -1;
}

static int vector_write(const char *path, const unsigned int *value, int count)
{
    char text[WALT_CAP_MAX * 12 + 1];
    size_t len = 0;
    for (int i = 0; i < count; i++)
        len += (size_t)snprintf(text + len, sizeof text - len, "%10u%c", value[i],
                               i + 1 == count ? '\n' : ' ');
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    ssize_t n;
    do { n = write(fd, text, len); } while (n < 0 && errno == EINTR);
    int rc = close(fd);
    return n == (ssize_t)len && rc == 0 ? 0 : -1;
}

static int cpu_mask_read(const char *path, uint64_t *mask)
{
    char text[512];
    if (read_text(path, text, sizeof text) != 0) return -1;
    const char *p = text;
    *mask = 0;
    while (isspace((unsigned char)*p)) p++;
    while (*p) {
        unsigned int first, last;
        if (!parse_uint(&p, 63, &first)) return -1;
        last = first;
        if (*p == '-') {
            p++;
            if (!parse_uint(&p, 63, &last) || last < first) return -1;
        }
        for (unsigned int i = first; i <= last; i++) {
            uint64_t bit = UINT64_C(1) << i;
            if (*mask & bit) return -1;
            *mask |= bit;
        }
        if (*p && *p != ',' && !isspace((unsigned char)*p)) return -1;
        while (isspace((unsigned char)*p)) p++;
        if (*p == ',') {
            p++;
            while (isspace((unsigned char)*p)) p++;
            if (!*p) return -1;
        }
    }
    return *mask ? 0 : -1;
}

int walt_cap_policy_order(const char *cpu_root, const int *policy_ids, int count, int *order)
{
    /* Match the OnePlus/Qualcomm WALT layout: one policy per topology
     * cluster, ascending cpu_capacity, tied by first CPU; four-cluster
     * kernels align the two middle clusters before assigning their IDs. */
    if (count < 1 || count > 4) return -1;
    char path[512];
    uint64_t possible, seen = 0;
    snprintf(path, sizeof path, "%s/possible", cpu_root);
    if (cpu_mask_read(path, &possible) != 0) return -1;

    unsigned int capacity[4], first_cpu[4], cluster_id[4];
    for (int i = 0; i < count; i++) {
        uint64_t mask;
        if (policy_ids[i] < 0) return -1;
        snprintf(path, sizeof path, "%s/cpufreq/policy%d/related_cpus", cpu_root, policy_ids[i]);
        if (cpu_mask_read(path, &mask) != 0 || (mask & seen) || (mask & ~possible)) return -1;
        seen |= mask;
        first_cpu[i] = (unsigned int)__builtin_ctzll(mask);
        for (uint64_t cpus = mask; cpus; cpus &= cpus - 1) {
            unsigned int cpu = (unsigned int)__builtin_ctzll(cpus), id[WALT_CAP_MAX];
            snprintf(path, sizeof path, "%s/cpu%u/topology/cluster_id", cpu_root, cpu);
            if (vector_read(path, id) != 1) return -1;
            if (cpu == first_cpu[i]) cluster_id[i] = id[0];
            else if (id[0] != cluster_id[i]) return -1;
        }
        for (int j = 0; j < i; j++) if (cluster_id[j] == cluster_id[i]) return -1;
        unsigned int value[WALT_CAP_MAX];
        snprintf(path, sizeof path, "%s/cpu%u/cpu_capacity", cpu_root, first_cpu[i]);
        if (vector_read(path, value) != 1 || !value[0]) return -1;
        capacity[i] = value[0];
        order[i] = i;
    }
    if (seen != possible) return -1;
    for (int i = 1; i < count; i++) {
        int k = i;
        while (k > 0) {
            int a = order[k - 1], b = order[k];
            if (capacity[a] < capacity[b] ||
                (capacity[a] == capacity[b] && first_cpu[a] < first_cpu[b])) break;
            order[k - 1] = b;
            order[k--] = a;
        }
    }
    if (count == 4 && capacity[order[1]] < capacity[order[2]]) {
        int second = order[1];
        order[1] = order[2];
        order[2] = second;
    }
    return 0;
}

static int uuid_valid(const char *id)
{
    if (strlen(id) != 36) return 0;
    for (size_t i = 0; i < 36; i++) {
        const int dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? id[i] != '-' : !isxdigit((unsigned char)id[i])) return 0;
    }
    return 1;
}

static int journal_save(const struct walt_cap *cap)
{
    int owned = 0;
    for (int i = 0; i < cap->count; i++) owned |= !!(cap->slot[i].owned || cap->slot[i].pending);
    if (!owned && !cap->yielded) return unlink(cap->journal) == 0 || errno == ENOENT ? 0 : -1;

    char tmp[sizeof cap->journal + 12];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", cap->journal);
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return -1; }
    int ok = fprintf(f, "KTU-WALT1 %s %d %u %s\n", cap->boot_id, cap->count,
                     cap->yielded, cap->context[0] ? cap->context : "-") >= 0;
    for (int i = 0; ok && i < cap->count; i++) {
        const struct walt_cap_slot *s = &cap->slot[i];
        ok = fprintf(f, "%u %u %u\n", s->original, s->owned, s->pending) >= 0;
    }
    if (fflush(f) != 0 || fsync(fd) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (ok && rename(tmp, cap->journal) == 0) return 0;
    unlink(tmp);
    return -1;
}

int walt_cap_init(struct walt_cap *cap, const char *journal, const char *boot_id)
{
    memset(cap, 0, sizeof *cap);
    if (!journal || !*journal || strlen(journal) >= sizeof cap->journal ||
        !boot_id || !uuid_valid(boot_id)) return -1;
    strcpy(cap->boot_id, boot_id);
    strcpy(cap->journal, journal);

    char buf[512], header[64], context[WALT_CAP_CONTEXT] = "";
    if (read_text(journal, buf, sizeof buf) != 0) return 0;
    snprintf(header, sizeof header, "KTU-WALT1 %s ", boot_id);
    if (strncmp(buf, header, strlen(header))) return 0; /* never recover a previous boot */
    const char *p = buf + strlen(header);
    unsigned int count, yielded;
    if (!parse_uint(&p, WALT_CAP_MAX, &count) || !count || *p++ != ' ' ||
        !parse_uint(&p, UINT32_MAX, &yielded) || *p++ != ' ') return 0;
    const char *ctx_end = strchr(p, '\n');
    if (!ctx_end || (size_t)(ctx_end - p) >= sizeof context) return 0;
    memcpy(context, p, (size_t)(ctx_end - p));
    context[ctx_end - p] = '\0';
    p = ctx_end + 1;
    cap->yielded = yielded;
    if (strcmp(context, "-")) snprintf(cap->context, sizeof cap->context, "%s", context);
    struct walt_cap_slot slots[WALT_CAP_MAX] = {{0}};
    for (unsigned int i = 0; i < count; i++) {
        const char *end = strchr(p, '\n');
        if (!end || end - p >= 40) return 0;
        char line[40];
        memcpy(line, p, (size_t)(end - p));
        line[end - p] = '\0';
        unsigned int values[WALT_CAP_MAX];
        if (vector_parse(line, values) != 3 ||
            (values[1] && values[1] >= values[0]) || values[2] > values[0]) return 0;
        slots[i] = (struct walt_cap_slot){values[0], values[1], values[2]};
        p = end + 1;
    }
    if (*p) return 0;
    memcpy(cap->slot, slots, sizeof slots);
    cap->count = (int)count;
    return 0;
}

/* A pending value is an intent recorded before the sysctl write. Recover
 * either the old cap or a verified exact write, never an unrelated value. */
static int observe(struct walt_cap *cap, const unsigned int *current)
{
    int changed = 0;
    for (int i = 0; i < cap->count; i++) {
        struct walt_cap_slot *slot = &cap->slot[i];
        if (!slot->owned && !slot->pending && !slot->original) continue;
        unsigned int expected = slot->owned ? slot->owned : slot->original;
        if (slot->pending && current[i] == slot->pending) {
            slot->owned = current[i] == slot->original ? 0 : current[i];
        } else if (current[i] != expected) {
            slot->owned = 0;
            slot->original = current[i];
            cap->yielded |= 1u << i;
            changed = 1;
        }
        changed |= !!slot->pending;
        slot->pending = 0;
    }
    return changed;
}

int walt_cap_update(struct walt_cap *cap, const char *node,
                    const unsigned int *targets, int count, const char *context)
{
    if (!cap->journal[0] || !node || !context || strlen(context) >= sizeof cap->context ||
        (targets && (count < 1 || count > WALT_CAP_MAX))) return -1;
    if (!targets && !cap->count) return 0;
    unsigned int current[WALT_CAP_MAX], next[WALT_CAP_MAX], verified[WALT_CAP_MAX];
    int n = vector_read(node, current);
    if (n < 1 || (targets && n != count) || (cap->count && n != cap->count)) return -1;

    struct walt_cap observed = *cap;
    observed.count = n;
    if (strcmp(observed.context, context)) {
        observed.yielded = 0;
        strcpy(observed.context, context);
    }
    int dirty = observe(&observed, current);
    struct walt_cap intent = observed;
    int changes = 0;
    for (int i = 0; i < n; i++) {
        struct walt_cap_slot *slot = &intent.slot[i];
        next[i] = current[i];
        if (intent.yielded & (1u << i)) continue;
        unsigned int original = slot->original ? slot->original : current[i];
        if (!targets) {
            next[i] = slot->owned ? original : current[i];
        } else {
            unsigned int target = targets[i];
            next[i] = target && target < original ? target : original;
        }
        if (next[i] == current[i]) continue;
        slot->original = original;
        slot->pending = next[i];
        changes++;
    }
    if (!changes) {
        if (dirty && journal_save(&observed) != 0) return -1;
        *cap = observed;
        return 0;
    }
    if (journal_save(&intent) != 0) return -1;
    /* The sysctl has no compare-and-swap. Recheck immediately before the
     * single full-vector write to narrow the window against other writers. */
    size_t bytes = (size_t)n * sizeof current[0];
    if (vector_read(node, verified) != n || memcmp(current, verified, bytes)) {
        *cap = observed;
        (void)journal_save(&observed);
        return -1;
    }
    *cap = intent;
    int rc = vector_write(node, next, n);
    if (vector_read(node, verified) != n) return -1; /* retain intent for retry/recovery */
    struct walt_cap applied = intent;
    observe(&applied, verified);
    if (journal_save(&applied) != 0) return -1;
    *cap = applied;
    return rc == 0 && !memcmp(verified, next, bytes) ? 1 : -1;
}
