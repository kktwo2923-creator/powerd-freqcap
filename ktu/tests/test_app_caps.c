/* SPDX-License-Identifier: GPL-3.0-or-later */
#define main original_powerd_main
#define smart_sample_read fixture_sample_read
#include "../src/ktuned_powerd.c"
#undef main
#undef smart_sample_read
#include <assert.h>
static int64_t ms = 1000;
static int temp = 36000;
struct smart_sample fixture_sample_read(struct smart_sampler *s, int64_t t, int interval,
                                       int screen, int game, int exempt)
{
    ms += 3000;
    return (struct smart_sample){.ms=ms,.epoch=1760000000 + ms/1000,.bucket=1,
        .interval_sec=3,.cpu_pct=12,.cpu_peak_pct=20,.soc_mc=temp,.skin_mc=-1,
        .gpu_pct=5,.screen_on=screen,.game=game,.exempt=exempt,.battery_pct=65};
}
static void put(const char *file, const char *s)
{
    FILE *f = fopen(file, "w"); assert(f && fputs(s,f) >= 0 && !fclose(f));
}
static void target(const char *pkg, const char *name, int low, int high, int gpu)
{
    snprintf(g_fg, sizeof g_fg, "%s", pkg);
    compute_limits();
    assert(!strcmp(g_scene_name, name));
    assert(g_pol[0].limit == (unsigned long)low * 30000);
    assert(g_pol[1].limit == (unsigned long)high * 40000);
    assert(effective_gpu_pct() == gpu);
}
int main(void)
{
    char dir[] = "/tmp/ktuca-XXXXXX"; assert(mkdtemp(dir) && !chdir(dir));
    g_npol=2; g_pol[0].avail_max=3000000; g_pol[1].avail_max=4000000;
    g_screen_confirmed=g_screen_on=g_fg_confirmed_for_game=1; g_c.dry_run=1;
    put("conf","LIMIT_MODE=advanced\nSCENE_ENABLED=1\nKTU_SOC_LAYOUT=1\nCPU_PCT_BIG=58\n"
        "CPU_PCT_MID2=67\nCPU_PCT_MID=71\nCPU_PCT_LITTLE=68\nGPU_PCT=42\nSCENE_MEDIA_PCT=100\n"
        "APP_CAP_MEDIA=41,44,47,53,32\nAPP_CAP_SOCIAL=46,48,51,56,35\nSCENE_SOCIAL_PCT=100\n"
        "SCENE_MEDIA_PKGS=com.a.media com.a.none\nSCENE_READING_PKGS=com.a.read\nSCENE_READING_PCT=15\n"
        "APP_CAP_READING=55,44,51,40,0\n");
    put("list","com.a.game\n");put("over","com.a.social\tsocial\ncom.a.none\tdefault\ncom.a.ban\tblacklist\n");
    load_conf("conf",&g_c);
    assert(!app_policies_load(&g_app_policies,"conf","list","over"));
    assert(pct_for_index(1,3)==71 && pct_for_index(1,4)==71 && pct_for_index(2,4)==67);
    target("com.a.none","interactive",68,58,42);
    target("com.a.media","media",53,41,32);
    target("com.a.social","social",56,46,35);
    target("com.a.read","reading",68,58,42); /* invalid row: global, never 15% times global */
    g_c.pct_big=20;g_c.pct_little=26;g_c.gpu_pct=12;
    target("com.a.media","media",53,41,32); /* app higher than global */
    target("com.a.none","interactive",26,20,12);
    g_scene.media_pct=80; target("com.a.media","media",42,32,32);
    g_c.scene_enabled=0;target("com.a.media","interactive",26,20,12);
    g_c.scene_enabled=1;g_scene.media_pct=100;
    target("com.a.game","game",100,100,12);assert(exempt_scene());
    target("com.a.ban","blacklist",100,100,12);assert(exempt_scene());
    g_screen_on=0;g_scene.static_pct=50;target("com.a.media","static",13,10,12);
    g_screen_on=1;g_c.limit_mode=LIMIT_SMART;smart_policy_reset(&g_smart);
    target("com.a.media","media",53,41,32);assert(!g_smart_active && !g_em_streak);
    int64_t stamp = g_smart.last_tick;g_notification=1;
    target("com.a.social","social",56,46,35);assert(stamp==g_smart.last_tick);
    g_notification=0;temp=94000;compute_limits();assert(g_smart_decision.state==SMART_SUSTAINED);
    assert(g_pol[0].limit<=56*30000 && g_pol[1].limit<=46*40000);
    put("conf","LIMIT_MODE=advanced\nSCENE_ENABLED=1\nSCENE_MEDIA_PCT=50\n");load_conf("conf",&g_c);
    assert(!g_c.soc_layout && !g_c.app_percent[APP_MEDIA][0] && pct_for_index(1,3)==67);
    target("com.a.media","media",13,10,70);
    put("over","broken\n");assert(app_policies_load(&g_app_policies,"conf","list","over"));
    assert(app_policies_find(&g_app_policies,"com.a.social")==APP_SOCIAL);
    app_policies_free(&g_app_policies);
    assert(!unlink("conf") && !unlink("list") && !unlink("over") && !chdir("/") && !rmdir(dir));
    puts("PASS app priority: lower/higher than global, slider, fallback, 3/4 clusters, thermal, EM, reload, migration");
}
