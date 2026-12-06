/* Default/unclassified foreground must use saved per-cluster cap as-is. */
#define main ktu_original_main
#include "../src/ktuned_powerd.c"
#undef main
#include <assert.h>
#include <stdio.h>

static void check(unsigned long little, unsigned long big, const char *scene) {
    compute_limits();
    if (g_pol[0].limit != little || g_pol[1].limit != big || strcmp(g_scene_name, scene)) {
        fprintf(stderr, "scene=%s cpu0=%lu cpu6=%lu (expected %s %lu %lu)\n",
                g_scene_name, g_pol[0].limit, g_pol[1].limit, scene, little, big);
        assert(0);
    }
}
int main(void) {
    g_npol = 2;
    g_pol[0].avail_max = 3628800;
    g_pol[1].avail_max = 4396800;
    unsigned long little[] = {384000, 537600, 691200, 787200, 883200, 998400, 1113600,
        1228800, 1324800, 1440000, 1555200, 1670400, 1785600, 1900800, 1996800,
        2112000, 2227200, 2361600, 2496000, 2611200, 2745600, 2899200, 3033600,
        3187200, 3302400, 3398400, 3513600, 3628800};
    unsigned long big[] = {768000, 883200, 1017600, 1132800, 1267200, 1382400,
        1497600, 1632000, 1747200, 1862400, 1977600, 2112000, 2227200,
        2438400, 2668800, 2880000, 3129600, 3398400, 3648000, 3763200,
        3859200, 3974400, 4070400, 4185600, 4262400, 4339200, 4396800};
    memcpy(g_pol[0].avail, little, sizeof little);
    memcpy(g_pol[1].avail, big, sizeof big);
    g_pol[0].navail = sizeof little / sizeof little[0];
    g_pol[1].navail = sizeof big / sizeof big[0];
    g_c.pct_little = 60;
    g_c.pct_big = 44;
    g_c.scene_enabled = 1;
    g_c.limit_mode = LIMIT_ADVANCED;
    /* A legacy SCENE_INTERACTIVE_PCT=75 may still exist on disk; it has no effect. */
    g_screen_on = 1;
    strcpy(g_fg, "com.example.ordinary");
    check(2112000, 1862400, "interactive");
    g_fg[0] = '\0';
    check(2112000, 1862400, "unknown");
    g_c.limit_mode = LIMIT_BASIC;
    strcpy(g_fg, "com.example.ordinary");
    check(2112000, 1862400, "interactive");
    g_c.limit_mode = LIMIT_ADVANCED;
    g_screen_on = 0;
    g_scene.static_pct = 30;
    check(537600, 768000, "static");
    puts("PASS normal/unknown use configured cap, screen-off multiplier remains independent");
    return 0;
}
