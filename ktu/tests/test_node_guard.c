/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cloud fixture only. Compare the same number of calls to the real daemon
 * decision / publication functions at a simulated one-second poll cadence. */
#define main powerd_main
#include "../src/ktuned_powerd.c"
#undef main
#include <assert.h>
static long long ms=100000;
static int err, attempts, intents, all, sticky, ticks, raced;
static char root[112];
static struct policy *p;
int __real_open(const char *, int, ...);
int __real_rename(const char *, const char *);
int __real_clock_gettime(clockid_t,struct timespec*);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts) {
    if(id!=CLOCK_MONOTONIC && id!=CLOCK_BOOTTIME) return __real_clock_gettime(id,ts);
    ts->tv_sec=ms/1000; ts->tv_nsec=(ms%1000)*1000000; return 0;
}
static void put(const char *f, unsigned long value) {
    int fd=__real_open(f,O_WRONLY|O_TRUNC|O_CREAT,0600);assert(fd>=0);
    char b[32];int n=snprintf(b,sizeof b,"%lu\n",value);assert(write(fd,b,n)==n);assert(!close(fd));
}
int __wrap_open(const char *path,int flags,...) {
    if(p && !strcmp(path,p->max_path) && (flags&O_ACCMODE)==O_WRONLY) {
        ++attempts;
        if(err){errno=err;return -1;}
        if(raced){raced=0;put(p->max_path,998400);}
    }
    if(flags&O_CREAT){va_list ap; va_start(ap,flags); int mode=va_arg(ap,int); va_end(ap);return __real_open(path,flags,mode);}
    return __real_open(path,flags);
}
int __wrap_rename(const char *a,const char *b) {
    int rc=__real_rename(a,b);
    if(!rc){
        all++;
        if(!strcmp(b,g_cap_journal_path)) intents++;
        const char *leaf=strrchr(b,'/');
        if(leaf && (!strcmp(leaf,"/state")||!strcmp(leaf,"/fg")))sticky++;
        if(leaf&&!strcmp(leaf,"/status"))ticks++;
    }
    return rc;
}
static void run(int count){
    for(int i=0;i<count;i++){
        p->limit=p->scene_limit=2112000;
        apply_once(); publish_fg("running");ms+=1000;
    }
}
static void reset(void){
    memset(g_pol,0,sizeof(g_pol));g_npol=1;p=g_pol;
    p->id=0;p->avail_max=3628800;p->navail=4;
    unsigned long f[]={384000,998400,2112000,3628800}; memcpy(p->avail,f,sizeof(f));
    snprintf(p->max_path,sizeof p->max_path,"%s/scaling_max_freq",root);
    snprintf(p->min_path,sizeof p->min_path,"%s/scaling_min_freq",root);
    snprintf(p->cur_path,sizeof p->cur_path,"%s/scaling_cur_freq",root);
    strcpy(g_scene_name,"interactive");strcpy(g_fg,"com.test.day");
    unlink(p->max_path);unlink(g_cap_journal_path);
    put(p->max_path,3628800); put(p->min_path,384000);put(p->cur_path,998400);
    assert(!chmod(p->max_path,0664));
    err=attempts=intents=all=sticky=ticks=raced=0;
}
static void summary(const char *name,int n){
    printf("METRIC v=%s case=%s polls=%d attempts=%d ledger=%d stable=%d status=%d total=%d max=%lu held=%d\n",KTU_VERSION,name,n,attempts,intents,sticky,ticks,all,read_ul(p->max_path),p->owns_cap);
    assert(ticks==n);
}
int main(int argc,char **argv){
    const int n=argc==2?atoi(argv[1]):300;
    assert(n>=10&&n<=1200);setbuf(stdout,NULL);
    strcpy(root,"/tmp/fcg-XXXXXX");assert(mkdtemp(root));strcpy(g_c.module_dir,root);
    char path[192],buf[6144];snprintf(path,sizeof path,"%s/run",root);assert(!mkdir(path,0700));
    snprintf(g_cap_journal_path,sizeof g_cap_journal_path,"%s/powerd.cap-ledger",root);
    strcpy(g_boot_id,"12345678-1234-1234-1234-123456789abc");g_screen_on=1;g_c.interval_sec=1;g_c.pct_little=60;
    reset(); run(n);summary("normal",n);assert(p->owns_cap && attempts==1 && read_ul(p->max_path)==2112000);
    assert(!release_owned_caps(0)&&read_ul(p->max_path)==3628800);
    reset();err=EACCES;assert(!chmod(p->max_path,0444));run(n);summary("readonly",n);
    int denied=attempts,logs=intents; assert(read_ul(p->max_path)==3628800&&!p->owns_cap&&!p->pending_target);
    assert(!chmod(p->max_path,0664));err=0;run(1);assert(p->owns_cap&&read_ul(p->max_path)==2112000);
    reset();err=EACCES;run(n);summary("denied",n);int acl=attempts;
    reset();run(1);put(p->max_path,384000);run(5);assert(!p->owns_cap&&!p->pending_target&&read_ul(p->max_path)==384000);
    put(p->max_path,3628800);run(3);int recovered=p->owns_cap && read_ul(p->max_path)==2112000;
    printf("RECOVERY v=%s same_context=%d max=%lu\n",KTU_VERSION,recovered,read_ul(p->max_path));
    if(KTU_VERSION_CODE==1415){assert(denied==n&&logs==2*n&&acl==n&&!recovered);puts("BASELINE_REPRODUCED");return 0;}
    assert(!denied && !logs && acl < n && recovered);
    snprintf(path,sizeof path,"%s/run/status",root);assert(!read_all(path,buf,sizeof buf)&&strstr(buf,"cpu_policy0="));
    assert(acl<=n/2); assert(sticky==0);
    /* A lower legitimate external ceiling must never be raised. */
    reset(); run(1);put(p->max_path,998400);run(5);
    assert(!p->owns_cap && read_ul(p->max_path)==998400 && attempts==1);
    strcpy(g_scene_name,"game");run(1);
    assert(!p->owns_cap && read_ul(p->max_path)==998400 && attempts==1);
    /* Synthetic invalid-low min + first OPP. Do not write it, even through
     * the final internal entry point. Strict numeric reads reject suffixes. */
    reset();put(p->min_path,100000);
    assert(set_cpu_limit(p,3628800,384000,"test")<0 && !attempts && !intents);
    int fd=__real_open(p->min_path,O_WRONLY|O_TRUNC);assert(fd>=0);
    assert(write(fd,"400000bad\n",10)==10); close(fd);run(1);
    assert(!attempts && !intents && !p->owns_cap && read_ul(p->max_path)==3628800);
    /* Dry-run may be entered with an old in-memory owned record. */
    reset();run(1);assert(p->owns_cap);g_c.dry_run=1;
    put(p->min_path,2112000);run(1);g_c.dry_run=0;
    assert(attempts==1 && read_ul(p->max_path)==2112000);
    /* A competitor can change the value while open succeeds. */
    reset();raced=1;run(1);assert(!p->owns_cap && !p->pending_target);
    assert(read_ul(p->max_path)==998400 && p->note==CPU_EXTERNAL);
    /* Deleting cached compatibility files must not break publication. */
    snprintf(path,sizeof path,"%s/state",root);assert(!unlink(path));run(1);
    assert(!read_all(path,buf,sizeof buf)&&!strcmp(buf,"running\n"));
    puts("PASS strict floor, no forced takeover, dry-run, writer race, compatibility-file repair");
    /* Boost may disappear across a game. Do not wait forever for a peak
     * that is not in the ordinary cpufreq table, or restore to that peak. */
    reset();put(p->max_path,4608000);run(1);put(p->max_path,384000);run(3);
    put(p->max_path,3628800);run(2);assert(!p->owns_cap && attempts==1);
    run(1);printf("BOOST_RETURN held=%d max=%lu\n",p->owns_cap,read_ul(p->max_path));
    assert(p->owns_cap && read_ul(p->max_path)==2112000 && attempts==2);
    assert(!release_owned_caps(0) && read_ul(p->max_path)==3628800);
    /* Same-boot restart with a released floor entry and an identical context.
     * Interrupt the observations so an unreadable tick cannot count as stable. */
    reset();
    FILE *journal=fopen(g_cap_journal_path,"w");assert(journal);
    fprintf(journal,"KTU-CPU2 %s\npolicy0=384000 0 0 com.test.day|interactive|0 0 0\n",g_boot_id);
    assert(!fclose(journal));load_cap_journal();run(1);assert(!attempts);
    assert(!unlink(p->min_path));run(1);assert(!attempts);
    put(p->min_path,384000);run(1);assert(!attempts);run(1);
    assert(attempts==1 && p->owns_cap && read_ul(p->max_path)==2112000);
    assert(!release_owned_caps(0) && read_ul(p->max_path)==3628800);
    puts("PASS same-boot stale floor and interrupted recovery window");
    /* The maximum may stay unchanged while the attribute is replaced. */
    reset();run(1);assert(p->owns_cap);int oldfd=__real_open(p->max_path,O_RDONLY);
    assert(oldfd>=0 && !unlink(p->max_path));put(p->max_path,2112000);run(1);
    assert(!p->owns_cap && !p->pending_target && attempts==1 && read_ul(p->max_path)==2112000);close(oldfd);
    /* Expiry must not fabricate ownership or a second write. Late exact
     * confirmation and a competing third value have different outcomes. */
    reset();p->baseline_max=p->last_observed_max=p->pending_from=3628800;
    p->pending_target=2112000;p->pending_until=ms+500;
    assert(!observe_cpu_request(p,3628800,"test") && p->note==CPU_SETTLING);
    ms+=1000;assert(!observe_cpu_request(p,3628800,"test") && p->note==CPU_IO);
    assert(!p->owns_cap && !attempts && !live_walt_target(p));
    put(p->max_path,2112000);assert(observe_cpu_request(p,2112000,"test") && p->owns_cap);
    p->pending_from=2112000;p->pending_target=3628800;p->pending_until=ms+500;
    put(p->max_path,998400);assert(observe_cpu_request(p,998400,"test") && !p->owns_cap);
    assert(!p->pending_target && !attempts);
    puts("PASS boost-to-regular recovery, same-value replacement and late/competing readback");
    puts("GUARD_TEST_OK");return 0;
}
