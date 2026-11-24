/* 让 powerd 的 getenv("POWERD_FOREGROUND_PACKAGE") 动态读取 run/app_fg */
typedef unsigned long size_t;
extern char **environ;
static char out[128];
static long sys6(long n,long a,long b,long c,long d,long e,long f){
 register long x8 __asm__("x8")=n; register long x0 __asm__("x0")=a; register long x1 __asm__("x1")=b;
 register long x2 __asm__("x2")=c; register long x3 __asm__("x3")=d; register long x4 __asm__("x4")=e; register long x5 __asm__("x5")=f;
 __asm__ volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3),"r"(x4),"r"(x5):"memory"); return x0;
}
static size_t slen(const char*s){size_t n=0;while(s&&s[n])n++;return n;}
static int scmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return (unsigned char)*a-(unsigned char)*b;}
static int sncmp(const char*a,const char*b,size_t n){while(n--){if(*a!=*b)return (unsigned char)*a-(unsigned char)*b;if(!*a)return 0;a++;b++;}return 0;}
static int isalnum_(int c){return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z');}
static long now_sec(void){long ts[2]={0,0};sys6(113,0,(long)ts,0,0,0,0);return ts[0];}
static int fresh_pkg(char *dst,size_t cap){
 int fd=(int)sys6(56,-100,(long)"/data/adb/modules/powerd_freqcap/run/app_fg",0,0,0,0);
 if(fd<0)return 0;
 char b[256]; long n=sys6(63,fd,(long)b,sizeof(b)-1,0,0,0); sys6(57,fd,0,0,0,0,0);
 if(n<=0)return 0; b[n]=0;
 long ts=0; size_t i=0; while(b[i]>='0'&&b[i]<='9'){ts=ts*10+(b[i]-'0');i++;}
 while(b[i]==' ')i++;
 size_t j=0; while(b[i]&&b[i]!=' '&&b[i]!='\n'&&j<cap-1){char c=b[i++];if(!(isalnum_(c)||c=='.'))return 0;dst[j++]=c;}
 dst[j]=0; if(!j)return 0;
 long now=now_sec(); return ts>0 && now-ts<=4 && now>=ts;
}
static void dbg(const char *s){int fd=(int)sys6(56,-100,(long)"/data/local/tmp/fgshim.log",0x441,0644,0,0);if(fd>=0){sys6(64,fd,(long)s,slen(s),0,0,0);sys6(57,fd,0,0,0,0,0);}}
char *getenv(const char *name){
 if(!name)return 0;
 if(scmp(name,"POWERD_FOREGROUND_PACKAGE")==0){
   dbg("special\n");
   if(fresh_pkg(out,sizeof(out))){dbg("pkg=");dbg(out);dbg("\n");return out;}
   dbg("stale\n");
 }
 size_t l=slen(name);
 for(char **e=environ;e&&*e;e++){
   if(sncmp(*e,name,l)==0 && (*e)[l]=='=')return *e+l+1;
 }
 return 0;
}
