/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_DEVICE_INFO_H
#define KTU_DEVICE_INFO_H

#include <stddef.h>

#define DI_STR   96
#define DI_LONG  128

/* Best-effort Android device identity. Filled from getprop when available,
 * otherwise from the usual build.prop locations under `root`. */
struct device_info {
    char model[DI_STR];
    char market[DI_LONG];
    char device[DI_STR];
    char build_product[DI_STR];
    char brand[DI_STR];
    char manufacturer[DI_STR];
    char board[DI_STR];
    char platform[DI_STR];
    char soc[DI_STR];
    char soc_vendor[DI_STR];
    char soc_family[DI_STR];
    char hardware[DI_STR];
    char android[32];
    char sdk[16];
    char build[DI_LONG];
    char source[24];
};

/* root: "" for the real filesystem, or a fixture prefix for tests.
 * use_getprop: 0 disables executing /system/bin/getprop (tests, restricted). */
int device_info_read(const char *root, int use_getprop, struct device_info *di);

/* One-line human summary, "-" for missing fields. */
void device_info_summary(const struct device_info *di, char *out, size_t n);

/* KEY=VALUE block for run/device and `powerd --device`. */
void device_info_block(const struct device_info *di, char *out, size_t n);

#endif
