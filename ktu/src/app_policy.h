/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KTU_APP_POLICY_H
#define KTU_APP_POLICY_H

#include <stddef.h>

enum app_strategy {
    APP_DEFAULT, APP_GAME, APP_MEDIA, APP_MUSIC, APP_SOCIAL, APP_READING,
    APP_NAVIGATION, APP_CAMERA, APP_BLACKLIST, APP_STRATEGY_COUNT
};

struct app_policy_entry;
struct app_policies {
    struct app_policy_entry *entries;
    size_t count, capacity, game_count;
    struct policy_strings *strings;
};

/* Load the legacy defaults and overlay the explicit per-app choices. A
 * stored `default` deliberately masks an inherited legacy assignment. On
 * error the previous snapshot is retained. Missing source files are empty. */
int app_policies_load(struct app_policies *policies, const char *conf,
                      const char *games, const char *overrides);
enum app_strategy app_policies_find(const struct app_policies *policies, const char *pkg);
void app_policies_print(const struct app_policies *policies);
void app_policies_free(struct app_policies *policies);

#endif
