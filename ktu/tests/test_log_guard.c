#define main daemon_main
#include "../src/ktuned_powerd.c"
#undef main
#include <assert.h>
static long long fake_now=1000000;
int __real_clock_gettime(clockid_t, struct timespec *);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts) {
    if (id!=CLOCK_MONOTONIC) return __real_clock_gettime(id,ts);
    ts->tv_sec=fake_now/1000; ts->tv_nsec=(fake_now%1000)*1000000; return 0;
}
static int lines(FILE *f) { fflush(stderr); rewind(f); int n=0,c; while((c=fgetc(f))!=EOF) n+=c=='\n'; fseek(f,0,SEEK_END); return n; }
int main(void) {
    /* Bionic may log once to fd 2 on a minimal initramfs without tzdata.
     * Prime libc before we capture the daemon's own stderr lines. */
    time_t t = time(NULL); struct tm local;
    assert(localtime_r(&t, &local) != NULL);
    FILE *f=tmpfile(); assert(f); int saved=dup(2); assert(dup2(fileno(f),2)>=0);
    g_pol[0].id=0; g_pol[1].id=6;
    for(int i=0;i<100;i++) { cpu_external(&g_pol[0],1000+i,"app|scene|1"); fake_now+=3000; }
    assert(lines(f)==1); assert(g_pol[0].baseline_max==1099 && !g_pol[0].owns_cap && g_pol[0].note==CPU_EXTERNAL);
    cpu_external(&g_pol[0],1500,"app|scene|1"); assert(lines(f)==2);
    cpu_external(&g_pol[1],2000,"app|scene|1"); assert(lines(f)==3);
    cpu_external(&g_pol[0],1600,"app|scene|2"); assert(lines(f)==4);
    struct backend_log b={0}; assert(backend_log_event(&b,"active","none")==1);
    assert(backend_log_event(&b,"yielded","cpu_external")==1);
    for(int i=0;i<100;i++) { assert(!backend_log_event(&b,"active","none")); assert(!backend_log_event(&b,"yielded","cpu_external")); }
    assert(backend_log_event(&b,"unavailable","node_io")==1);
    assert(backend_log_event(&b,"unavailable","topology")==1);
    assert(!backend_log_event(&b,"unavailable","topology"));
    fake_now+=LOG_WINDOW_MS; assert(backend_log_event(&b,"unavailable","topology")==2);
    char dir[]="/tmp/ktu-rotation-XXXXXX"; assert(mkdtemp(dir)); snprintf(g_log_path,sizeof g_log_path,"%s/powerd.log",dir);
    FILE *old=fopen(g_log_path,"w"); assert(old); fputs("startup cause\n",old); fclose(old);
    rotate_log(); char prev[600],buf[128]; snprintf(prev,sizeof prev,"%s.1",g_log_path); old=fopen(prev,"r"); assert(old && fgets(buf,sizeof buf,old) && !strcmp(buf,"startup cause\n")); fclose(old);
    assert(dup2(saved,2)>=0); close(saved); fclose(f); unlink(prev); unlink(g_log_path); rmdir(dir);
    puts("PASS log dedup: 100 external changes -> first + timed summary, independent policy/context, ownership current; WALT flaps/errors; rotation retains cause");
}
