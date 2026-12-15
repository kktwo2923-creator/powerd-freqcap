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
    int ms,other,gen,mask;
    po_clear(&c,"off");
    while(scanf("%d%d%d%d%d%d%d%d%d%d%d",&ms,&other,&gen,&mask,&s.game,&s.exempt,&s.screen_on,
                &s.discharging,&s.cpu_pct,&s.skin_mc,&s.gpu_pct)==11){
        s.ms=ms; p[0].missing=mask&1; p[1].missing=mask&2;
        po_tick(&c,&s,other?"com.test.b":"com.test.a",gen,p,2);
        struct po_report *r=&c.report;
        printf("%s %d %d %d %d %d %d %d\n",r->state,r->windows,r->latest_uw,r->policy,
               r->low_khz,r->high_khz,r->low_uw,r->high_uw);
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
    def exercise(kind):
        t=[100,30,0,0]; u=[5,10]; val=3500000
        put('bl/display/brightness',70);put(bat+'voltage_now',4000000);put(bat+'charge_full',5000000)
        with subprocess.Popen([binary],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True) as task:
            try:
                for i in range(61):
                    a=[1000+i*5000,0,1,1,0,0,1,1,10,30000,10]
                    j=max(0,i-1)//12; side=int(j in (1,2))
                    if i:
                        idx=side
                        if kind=='nonadjacent': idx*=2
                        if kind=='boost': idx=3
                        if kind=='mixed' and i<=5: idx=1
                        if kind=='same': idx=0
                        t[idx]+=5*tick_per_sec
                        u[side if kind=='both' else 0]+=5*tick_per_sec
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
                    got=task.stdout.readline().strip().split(); assert len(got)==8, (kind,i,got)
                    if got[0] not in ('warming','collecting','paired','unmatched'):return got
                    if i==48 and kind!='expiry':return got
                raise AssertionError((kind,got))
            finally:task.stdin.close();assert task.wait(4)==0
    assert exercise('normal')=='paired 4 1440000 0 400000 800000 1440000 1728000'.split()
    assert exercise('reverse')=='paired 4 1728000 0 400000 800000 1728000 1440000'.split()
    print('PASS 4x60s virtual time: forward and reversed whole-device readings; no inferred saving')
    bad={'boundary':'fg generation gap','guard':'game exempt screen charge busy hot gpu no_missing',
         'meter':'bad_voltage stationary','drift':'increase drift','residency':'rollback boost mixed malformed',
         'unmatched':'nonadjacent same both model_only noise cpu','expired':'expiry'}
    for why,cases in bad.items():
        for name in cases.split():
            v=exercise(name)
            assert v[0]==why and v[3:]==['-1','0','0','0','0'],(name,v)
            if why!='unmatched':assert v[1:3]==['0','0'],(name,v)
    print('PASS',sum(len(c.split()) for c in bad.values()),'observer vetoes, meter, residency, drift, load, ambiguous pairs and expiry')

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='po-') as d:run(Path(d).resolve())
