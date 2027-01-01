/* SPDX-License-Identifier: GPL-3.0-or-later */
#define KTU_CPU_ROOT "test-cpu"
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
        .cpu_weighted_pct=-1,.cpu_psi_pct=-1,
        .gpu_pct=5,.screen_on=screen,.game=game,.exempt=exempt,.battery_pct=65,.discharging=1};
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
static void thermal_receipt(void)
{
    /* The user cap (40% of 3 GHz) is below both SMART envelopes. If AUTO
     * forgets an already verified 1.1 GHz OPP, heat would raise it to 1.2. */
    assert(!mkdir(KTU_CPU_ROOT, 0700));
    assert(!mkdir(KTU_CPU_ROOT "/cpufreq", 0700));
    assert(!mkdir(KTU_CPU_ROOT "/cpufreq/policy0", 0700));
    const char *table = KTU_CPU_ROOT "/cpufreq/policy0/scaling_available_frequencies";
    put(table, "300000 1100000 1200000 3000000\n");
    g_pol[0] = (struct policy){.id=0,.avail_max=3000000,.navail=4,
        .avail={300000,1100000,1200000,3000000},.min_path="min",.max_path="max"};
    g_pol[1] = (struct policy){.id=1,.avail_max=4000000};
    g_npol=2; g_c.pct_little=40; g_c.limit_mode=LIMIT_SMART; g_c.energy=EM_AUTO;
    g_em_load_attempts=1; g_em_retry_ms=INT64_MAX; g_c.dry_run=0;
    strcpy(g_boot_id, "11111111-2222-3333-4444-555555555555");
    strcpy(g_cap_journal_path, "test-ledger");
    strcpy(g_fg, "com.a.none");
    smart_policy_reset(&g_smart);
    struct policy *p=&g_pol[0];
    temp=36000; put("min", "300000\n"); put("max", "3000000\n");
    for (int i=0;i<5;++i) { compute_limits(); apply_once(); }
    assert(p->compat_selected==1100000 && p->owns_cap && read_ul("max")==1100000);
    temp=85000;
    for (int i=0;i<4;++i) {
        compute_limits(); apply_once();
        assert(g_smart_decision.state==SMART_SUSTAINED && !p->auto_count);
        assert(!p->compat_selected && !p->em_selected && p->limit==1100000 && read_ul("max")==1100000);
    }
    put("max", "1000000\n"); compute_limits(); apply_once();
    assert(!p->owns_cap && read_ul("max")==1000000);
    ++g_config_generation; compute_limits(); apply_once();
    assert(!p->em_held && read_ul("max")==1000000);
    assert(!unlink("min") && !unlink("max") && !unlink(g_cap_journal_path) && !unlink(table));
    assert(!rmdir(KTU_CPU_ROOT "/cpufreq/policy0") && !rmdir(KTU_CPU_ROOT "/cpufreq") && !rmdir(KTU_CPU_ROOT));
    puts("PASS thermal AUTO: 1200 -> 1100 MHz held; external 1000 MHz untouched");
}

static void test_gpu_gaps(void)
{
    const unsigned long tight = 382000000, global = 422000000;
    g_screen_confirmed=g_screen_on=g_c.scene_enabled=1;
    g_fg[0]=0;
    strcpy(g_scene_name,"unknown");
    struct gpu_gap start = {.last_ms=5000,.hz=tight}, gap = start;
    assert(gpu_gap_target(&gap,6000,1,global,tight)==tight && gap.held);
    assert(gpu_gap_target(&gap,8000,1,global,tight)==tight && gap.last_ms==5000);
    assert(!gpu_gap_target(&gap,5000+GPU_GAP_MS,1,global,tight) && !gap.held && !gap.hz);
    gap=start; assert(!gpu_gap_target(&gap,6000,1,342000000,tight) && !gap.hz);
    gap=start; assert(!gpu_gap_target(&gap,6000,1,global,global));
    gap=start; assert(!gpu_gap_target(&gap,6000,0,global,tight));
    gap=start; assert(!gpu_gap_target(&gap,4000,1,global,tight));
    g_screen_on=0; gap=start; assert(!gpu_gap_target(&gap,6000,1,global,tight));g_screen_on=1;
    const char *scenes[]={"game","blacklist","interactive","static","camera"};
    for(size_t i=0;i<sizeof scenes/sizeof *scenes;++i){
        gap=start; strcpy(g_scene_name,scenes[i]);
        assert(!gpu_gap_target(&gap,6000,1,global,tight) && !gap.hz);
    }
    struct gpu_health h={0};
    struct gpu_cap_reading r={.current_hz=global};
    record_gpu_health(&h,&r,"pending",tight,100);
    assert(!h.elapsed && h.pending && h.samples==1 && h.above==1);
    record_gpu_health(&h,&r,"pending",tight,34100);
    assert(h.elapsed==34000 && h.samples==2 && h.above==2);
    r.current_hz=tight;
    record_gpu_health(&h,&r,"active",tight,34120);
    assert(!h.pending && h.elapsed==34020 && h.samples==3 && h.above==2);
    record_gpu_health(&h,&r,"idle",0,35120);
    assert(h.elapsed==0 && h.samples==3 && h.above==2);
    puts("PASS GPU transition: bounded hold, stricter global, disable, game, screen, clock and counters");
}
int main(void)
{
    test_gpu_gaps();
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
    put("conf", "SCENE_ENABLED=1\nKTU_SOC_LAYOUT=1\nAPP_CAP_MEDIA=40,45,46,60,32\n"
        "SCENE_MEDIA_PCT=50\nSCENE_MEDIA_CAP=2499999,2100000,1700000,0,659000000\n"
        "SCENE_STATIC_CAP=9999999,0,0,1,720000000\nSCENE_STATIC_PCT=5\n"
        "SCENE_READING_CAP=2000000,0,0,1300000,0\n");
    load_conf("conf", &g_c);
    for (int i=0; i<4; ++i) g_pol[i]=(struct policy){.avail_max=3000000,
        .avail={300000,900000,1300000,1700000,2000000,2100000,2412345,3000000},.navail=8};
    strcpy(g_fg,"com.a.media");
    for (g_npol=2; g_npol<=4; ++g_npol) {
        compute_limits();
        assert(g_pol[0].limit==900000 && g_pol[g_npol-1].limit==2412345);
        if (g_npol>=3) assert(g_pol[1].limit==1700000);
        if (g_npol==4) assert(g_pol[2].limit==2100000);
        assert(g_scene_cap && g_scene_cap[4]==659000000);
    }
    g_npol=2;
    g_pol[1].hardware_max=3200000;
    g_c.scene_cap[APP_MEDIA][0]=3200000;
    compute_limits(); assert(g_pol[1].limit==3200000 && g_pol[0].limit==900000);
    g_c.scene_cap[APP_MEDIA][0]=3000000;
    compute_limits(); assert(g_pol[1].limit==3000000);
    g_pol[1].hardware_max=0;
    g_screen_on=0; compute_limits();
    assert(g_pol[0].limit==300000 && g_pol[1].limit==3000000 && g_scene_cap[4]==720000000);
    g_screen_on=1; strcpy(g_fg,"com.a.read"); compute_limits();
    assert(g_pol[1].limit==2000000 && g_pol[0].limit==1300000 && effective_gpu_pct()==70);
    strcpy(g_fg,"com.a.game"); compute_limits(); assert(exempt_scene() && !g_scene_cap);
    strcpy(g_fg,"com.a.ban"); compute_limits(); assert(exempt_scene() && !g_scene_cap);
    put("conf", "SCENE_MEDIA_CAP=1,2,3,4,5x\nSCENE_READING_CAP=1,2,3,4\n"); load_conf("conf",&g_c);
    for (int i=0; i<APP_STRATEGY_COUNT; ++i)
        for (int j=0; j<5; ++j) assert(!g_c.scene_cap[i][j]);
    puts("PASS scene kHz/Hz: 2/3/4 clusters, exact OPP, fallback, floor/top, exempt, malformed reload");
    thermal_receipt();
    put("over","broken\n");assert(app_policies_load(&g_app_policies,"conf","list","over"));
    assert(app_policies_find(&g_app_policies,"com.a.social")==APP_SOCIAL);
    app_policies_free(&g_app_policies);
    assert(!unlink("conf") && !unlink("list") && !unlink("over") && !chdir("/") && !rmdir(dir));
    puts("PASS app priority: lower/higher than global, slider, fallback, 3/4 clusters, thermal, EM, reload, migration");
}
