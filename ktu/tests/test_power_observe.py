#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the real observer against a private tree, feed deterministic virtual time."""
import os, shlex, subprocess, tempfile
from pathlib import Path

SRC=Path(__file__).resolve().parents[1]/'src'
DRIVER=r'''
#include "power_observe.h"
#include <stdio.h>
#include <string.h>
int main(void) {
    struct po_ctx c={0};
    struct po_domain p[2]={{0,3,(unsigned long[]){400000,800000,1200000},true},
                           {6,2,(unsigned long[]){800000,1600000},false}};
    struct smart_sample s={.interval_sec=5,.cpu_pct=10,.cpu_peak_pct=20,.gpu_pct=10,
                          .soc_mc=38000,.skin_mc=30000,.battery_pct=70,.discharging=1,.screen_on=1};
    int ms,other,gen,mask,op;
    memset(&c,0xa5,sizeof c); /* off must be safe even on first use. */
    po_clear(&c,"off");
    while(scanf("%d%d%d%d%d%d%d%d%d%d%d%d",&ms,&other,&gen,&mask,&s.game,&s.exempt,&s.screen_on,
                &s.discharging,&s.cpu_pct,&s.skin_mc,&s.gpu_pct,&op)==12){
        s.ms=ms; p[0].missing=mask&1; p[1].missing=mask&2;
        struct po_domain q[2]={p[0],p[1]};
        static const unsigned long duplicate[]={800000,800000};
        if(op==1) q[0].table=NULL;
        if(op==2) q[1].table=duplicate;
        if(op==3) q[0].count=0;
        if(op==4) q[0].id=q[1].id;
        if(op>=5 && op<=8) po_clear(&c, (const char *[]){"reset","off","model","guard"}[op-5]);
        else po_tick(&c,&s,other?"com.test.b":"com.test.a",gen,q,2);
        struct po_report *r=&c.report,*h=&c.recent;
        printf("%s %d %d %d %d %d %d %d %s %d %d %d %d %d %d %d %lld %d %lld\n",
               r->state,r->windows,r->latest_uw,r->policy,r->low_khz,r->high_khz,r->low_uw,r->high_uw,
               h->state?h->state:"-",h->windows,h->latest_uw,h->policy,h->low_khz,h->high_khz,h->low_uw,
               h->high_uw,(long long)c.recent_ms,c.samples,(long long)(c.previous_ms-c.window_ms));
        fflush(stdout);
    }
    return 0;
}
'''

def run(root):
    driver=root/'test.c'; driver.write_text(DRIVER)
    binary=root/'test'
    flags=[f'-DKTU_{key}="{root/sub}"' for key,sub in [('CPU_ROOT','cpu'),('SMART_SYSFS_ROOT','sys'),('BACKLIGHT_ROOT','bl')]]
    subprocess.run(shlex.split(os.environ.get('CC','cc'))+['-O2','-Wall','-Wextra','-Werror','-I',SRC,*flags,
                   '-o',binary,driver,SRC/'power_observe.c'],check=True)
    bat='sys/class/power_supply/battery/'
    def put(name,v):
        p=root/name;p.parent.mkdir(exist_ok=True,parents=True);p.write_text(str(v)+'\n')
    def tis(k,rows):
        put(f'cpu/cpufreq/policy{k}/stats/time_in_state','\n'.join(f'{f} {t}' for f,t in rows))
    tick_per_sec=os.sysconf('SC_CLK_TCK')
    ops={'null_table':1,'duplicate':2,'empty_table':3,'duplicate_id':4,
         'reset':5,'off':6,'model':7,'guard':8}
    pair='paired 4 1440000 0 400000 800000 1440000 1728000'.split()
    empty='- 0 0 0 0 0 0 0 0'.split()
    def exercise(kind):
        t=[100,30,0,0]; u=[5,10]; val=3500000
        put('bl/display/brightness',70);put(bat+'voltage_now',4000000);put(bat+'charge_full',5000000)
        aux=root/'bl/aux'
        (aux/'bl_power').unlink(missing_ok=True)
        if kind in ('second_dark','switch','blanked','two_lit','dark','bad_panel','bad_power'):
            put('bl/aux/brightness',0)
        elif aux.exists():
            (aux/'brightness').unlink();aux.rmdir()
        if kind in ('blanked','two_lit','bad_power'):
            put('bl/aux/brightness',70)
            put('bl/aux/bl_power',{'blanked':4,'two_lit':0,'bad_power':'?'}[kind])
        if kind=='dark':put('bl/display/brightness',0)
        if kind=='bad_panel':put('bl/aux/brightness','?')
        with subprocess.Popen([binary],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True) as task:
            try:
                for i in range(61):
                    step={'jitter':5500,'late':6000,'slow':7100,'edge':6000}.get(kind,5000)
                    elapsed=i*step-(1000 if kind=='edge' and i==12 else 0)
                    a=[1000+elapsed,0,1,1,0,0,1,1,10,30000,10,0]
                    if i==1 and kind=='switch':
                        put('bl/display/brightness',0);put('bl/aux/brightness',70)
                    if i==13 and kind in ops:a[11]=ops[kind]
                    if kind=='new_fg' and i>=13:a[1]=1
                    if kind=='old_pair' and i>=49:a[1]=1
                    if kind=='charging' and i==13:a[7]=0
                    j=max(0,i-1)//12; side=int(j in (1,2))
                    if i:
                        idx=side
                        if kind=='nonadjacent': idx*=2
                        if kind=='boost': idx=3
                        if kind=='mixed' and i<=5: idx=1
                        if kind=='same': idx=0
                        ticks=elapsed*tick_per_sec//1000-(i-1)*step*tick_per_sec//1000
                        t[idx]+=ticks
                        u[side if kind=='both' else 0]+=ticks
                        val-=500+100*(1-side if kind=='reverse' else side)
                    if kind=='stationary': val=3500000
                    if kind=='noise' and j==3: val-=200
                    if kind=='cpu' and side: a[8]=16
                    if kind=='model_only': a[3]=2
                    if i==1:
                        for reason,key,x in [('fg',1,1),('generation',2,2),('game',4,1),('exempt',5,1),('screen',6,0),('charge',7,0),('busy',8,99),('hot',9,48000),('gpu',10,-1),('gap',0,99999),('no_missing',3,0)]:
                            if kind==reason:a[key]=x
                        if kind=='drift':put('bl/display/brightness',71)
                        if kind=='bad_voltage':put(bat+'voltage_now',4000)
                        if kind=='increase':val=3500001
                    if kind=='rollback' and i==12:t[0]=1
                    put(bat+'charge_counter',val)
                    tis(0,zip([400000,800000,1200000,1400000],t));tis(6,zip([800000,1600000],u))
                    if kind=='malformed':tis(0,[(400000,0),(400000,100)])
                    task.stdin.write(' '.join(map(str,a))+'\n');task.stdin.flush()
                    line=task.stdout.readline().split(); assert len(line)==19, (kind,i,line)
                    got,history,progress=line[:8],line[8:17],line[17:]
                    if i==0:assert history==empty,(kind,i,line)
                    if kind=='jitter':
                        if i==11:assert got[:3]==['warming','0','0'] and history==empty and progress==['11','60500'],line
                        if i==12:assert got[:3]==['collecting','1','1309090'] and history==got+['67000'] and progress==['0','0'],line
                    if kind=='edge' and i==12:
                        assert history==got+['72000'] and progress==['0','0'],line
                        return got
                    if kind in ('slow','late'):
                        assert history==empty,line
                        if got[0]=='meter':assert i==(10 if kind=='slow' else 12),line
                    if kind in ops or kind in ('new_fg','charging'):
                        if i==12:
                            assert got[:3]==['collecting','1','1440000'] and history==got+['61000'],line
                            saved=history
                        if i==13:
                            state=kind if kind in ('reset','off','model','guard') else ('guard' if kind=='charging' else 'boundary' if kind=='new_fg' else 'table')
                            assert got==[state,'0','0','-1','0','0','0','0'] and progress==['0','0'],line
                            assert history==(empty if state in ('reset','off','model') else saved),line
                            if kind!='new_fg':return got
                            continue
                        if 14<=i<26:assert got[:3]==['warming','0','0'] and history==saved,line
                        if i==26:
                            assert got==['collecting','1','1728000','-1','0','0','0','0'] and history==got+['131000'],line
                            return got
                    if kind in ('old_pair','expiry') and i>=48:
                        assert history==pair+['241000'],line
                        if kind=='old_pair' and i>=49:
                            assert got[:3]==['boundary' if i==49 else 'warming','0','0'],line
                            if i==50:return got
                            continue
                    if got[0] not in ('warming','collecting','paired','unmatched'):return got
                    if i==48 and kind not in ('expiry','old_pair'):return got
                raise AssertionError((kind,got))
            finally:task.stdin.close();assert task.wait(4)==0
    jitter=exercise('jitter')
    assert jitter=='paired 4 1309090 0 400000 800000 1309090 1570909'.split(),jitter
    assert exercise('edge')[:3]==['collecting','1',str(6000*4000000*36//710000)]
    for display in ('normal','second_dark','blanked'):assert exercise(display)==pair
    assert exercise('reverse')=='paired 4 1728000 0 400000 800000 1728000 1440000'.split()
    print('PASS 4x60s virtual time: forward and reversed whole-device readings; no inferred saving')
    assert exercise('new_fg')[0]=='collecting' and exercise('old_pair')[0]=='warming'
    for action in ('reset','off','model'):assert exercise(action)[0]==action
    print('PASS 11x5.5s waits, 12x5.5s accepted; one lit panel, recent window/pair isolation and resets')
    bad={'boundary':'fg generation gap','guard':'game exempt screen charge busy hot gpu no_missing charging guard',
         'meter':'bad_voltage stationary late slow','drift':'increase drift switch','residency':'rollback boost mixed malformed',
         'panel':'two_lit dark bad_panel bad_power','table':'null_table duplicate empty_table duplicate_id',
         'unmatched':'nonadjacent same both model_only noise cpu','expired':'expiry'}
    for why,cases in bad.items():
        for name in cases.split():
            v=exercise(name)
            assert v[0]==why and v[3:]==['-1','0','0','0','0'],(name,v)
            if why!='unmatched':assert v[1:3]==['0','0'],(name,v)
    print('PASS',sum(len(c.split()) for c in bad.values()),'observer vetoes, meter, residency, drift, load, ambiguous pairs and expiry')

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='po-') as d:run(Path(d).resolve())
