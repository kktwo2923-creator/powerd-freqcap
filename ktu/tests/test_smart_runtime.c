/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the actual daemon fast path without real sensor or frequency writes. */
#define main original_powerd_main
#define smart_sample_read fixture_sample_read
#include "../src/ktuned_powerd.c"
#undef smart_sample_read
#undef main
#include <assert.h>

static int64_t ms = 1000;
static int cpu = 15, gpu = 0, soc = 38000, skin = 30000;
static struct smart_sample last;
struct smart_sample fixture_sample_read(struct smart_sampler *s, int64_t t, int interval,
                                     int screen, int game, int exempt)
{
    (void)s; (void)t;
    last = (struct smart_sample){.ms = ms, .epoch = 1760000000 + ms/1000,
        .interval_sec = interval, .bucket = 6, .cpu_pct = cpu, .gpu_pct = gpu,
        .cpu_weighted_pct = -1, .cpu_psi_pct = -1,
        .soc_mc = soc, .skin_mc = skin, .battery_pct = 65, .discharging = 1,
        .screen_on = screen, .game = game, .exempt = exempt};
    ms += 3000;
    return last;
}

static void init_fixture(void)
{
    g_c.limit_mode = LIMIT_SMART;
    g_c.scene_enabled = 1;
    g_c.pct_little = 60;
    g_c.pct_big = 44;
    g_c.interval_sec = 3;
    g_scene.static_pct = 30;
    g_scene.media_pct = 35;
    g_npol = 2;
    g_screen_on = 1;
    g_c.dry_run = 1;
    strcpy(g_smart_path, "/dev/null/never-written");
    g_pol[0].avail_max = 3628800;
    g_pol[1].avail_max = 4396800;
    unsigned long low[] = {384000, 537600, 691200, 787200, 883200, 998400,
        1113600, 1228800, 1324800, 1440000, 1555200, 1785600, 1900800, 2112000, 3628800};
    unsigned long high[] = {768000, 883200, 1017600, 1132800, 1267200, 1382400, 1497600,
        1632000, 1747200, 1862400, 1977600, 2112000, 2227200, 4396800};
    memcpy(g_pol[0].avail, low, sizeof low);
    memcpy(g_pol[1].avail, high, sizeof high);
    g_pol[0].navail = sizeof low / sizeof low[0];
    g_pol[1].navail = sizeof high / sizeof high[0];
    smart_policy_reset(&g_smart);
}

int main(void)
{
    init_fixture();
    g_fg[0] = '\0';
    compute_limits();
    printf("no foreground: scene=%s state=%s low=%lu high=%lu\n", g_scene_name,
        smart_state_name(g_smart_decision.state), g_pol[0].limit, g_pol[1].limit);
    fflush(stdout);
    assert(!strcmp(g_scene_name, "unknown") && !last.exempt);
    assert(g_smart_decision.state == SMART_LIGHT_IDLE);
    assert(g_pol[0].limit < 2112000 && g_pol[1].limit < 1862400);
    unsigned long light = g_pol[0].limit;
    cpu = 96;
    for (int i = 0; i < 8; ++i) compute_limits();
    assert(g_smart_decision.state == SMART_HEAVY && g_pol[0].limit > light && g_pol[0].limit <= 2112000);
    soc = 88000;
    compute_limits();
    assert(g_smart_decision.state == SMART_SUSTAINED && g_pol[0].limit <= 2112000);
    strcpy(g_fg, "com.android.systemui");
    compute_limits();
    assert(g_smart_decision.state == SMART_EXEMPT && exempt_scene());
    strcpy(g_fg, "com.example.normal");
    g_c.limit_mode = LIMIT_ADVANCED;
    compute_limits();
    assert(g_pol[0].limit == 2112000 && g_pol[1].limit == 1862400);
    puts("PASS: foreground gap does not disable adaptive caps, normal mode unchanged");
}
