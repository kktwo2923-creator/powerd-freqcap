#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic Linux 6.1 and 5.x EM plus a captured modern EM; no live nodes."""
import json, shutil, subprocess, tempfile
from pathlib import Path
from test_energy import build, populate, put

F = [400000,500000,600000,700000,750000,800000,900000,960000,1000000]
MW = [41,60,61,77,90,96,117,130,150]
COST = [102500,120000,101666,110000,120000,120000,130000,135416,150000]
SKIP = [1,1,0,0,1,0,0,0,0]
CAP = [409,512,614,716,768,819,921,983,1024]


def core(root):
    """Exercise the public core without a daemon, EM tree or sysfs mounts."""
    import os, shlex
    src=Path(__file__).resolve().parents[1]/'src'
    prog=root/'probe'
    driver=r'''
#include "energy_plan.h"
#include <assert.h>
#include <string.h>
int main(int argc, char **argv) {
    assert(argc == 2);
    const char *root = argv[1];
    const unsigned long f[] = {810000,900000,1000000};
    const unsigned long bad[] = {899999,1000000};
    const unsigned long reversed[] = {1000000,900000};
    const unsigned long duplicate[] = {900000,1000000,1000000};
    assert(!strcmp(em_mode_name(EM_COMPAT), "compat"));
    assert(!strcmp(em_mode_name(EM_APPLY), "apply"));
    assert(!strcmp(em_mode_name(EM_OBSERVE), "observe"));
    assert(!strcmp(em_mode_name(EM_OFF), "off"));
    assert(!strcmp(em_mode_name((enum em_mode)99), "off"));
    assert(em_regular_verified(root, 0, f+1, 2, 1000000));
    assert(em_regular_verified(root, 1, f, 3, 1000000));
    assert(!em_regular_verified(root, 1, f+1, 2, 1000000));
    assert(!em_regular_verified(root, 0, f, 3, 1000000));
    assert(!em_regular_verified(root, 0, f+1, 2, 1100000));
    assert(!em_regular_verified(root, 0, reversed, 2, 900000));
    assert(!em_regular_verified(root, 0, duplicate, 3, 1000000));
    assert(!em_regular_verified(root, 0, NULL, 2, 1000000));
    assert(!em_regular_verified(root, 2, f+2, 1, 1000000));
    for (int id=3; id<=9; ++id) assert(!em_regular_verified(root, id, f+1, 2, 1000000));
    unsigned long many[65];
    for (int i=0; i<65; ++i) many[i]=1000000+i;
    assert(em_regular_verified(root, 10, many, 64, 1000063));
    assert(!em_regular_verified(root, 11, many, 65, 1000064));
    assert(!em_regular_verified(root, 11, many, 64, 1000063));
    for (int s=SMART_WAITING; s<=SMART_EXEMPT; ++s) {
        unsigned long expected = s == SMART_LIGHT_IDLE ? 900000 : 1000000;
        assert(em_compat_suggest(f, 3, 1000000, s) == expected);
    }
    const enum smart_state light = SMART_LIGHT_IDLE;
    assert(em_compat_suggest(f, 3, 1000000, light) == 900000);
    assert(em_compat_suggest(f, 3, 900000, light) == 810000);
    assert(em_compat_suggest(f, 3, 810000, light) == 810000);
    assert(em_compat_suggest(f, 3, 950000, light) == 950000);
    assert(em_compat_suggest(f, 3, 1100000, light) == 1100000);
    assert(em_compat_suggest(bad, 2, 1000000, light) == 1000000);
    assert(em_compat_suggest(reversed, 2, 900000, light) == 900000);
    assert(em_compat_suggest(duplicate, 3, 1000000, light) == 1000000);
    assert(em_compat_suggest(many, 65, 1000064, light) == 1000064);
    assert(em_compat_suggest(NULL, 2, 1000000, light) == 1000000);
    return 0;
}
'''
    subprocess.run(shlex.split(os.environ.get('CC','cc'))+['-O2','-Wall','-Wextra','-Werror',
                   '-I',src,'-o',prog,src/'energy_plan.c','-x','c','-'],input=driver,text=True,check=True)
    def node(i,name='scaling_available_frequencies'):
        return root/f'cpufreq/policy{i}'/name
    put(node(0),'1000000 900000 ')
    put(node(0,'scaling_boost_frequencies'),1100000)
    put(node(1),'810000 900000 1000000')
    put(node(2),1000000)
    put(node(3,'cpuinfo_max_freq'),1000000)
    put(node(3,'scaling_boost_frequencies'),'900000 1000000')
    put(node(4),'900000 1000000 900000')
    put(node(5),'900000 1000000x')
    put(node(6),'900000\n1000000')
    put(node(7),'890000 1000000')
    node(8).parent.mkdir(); node(8).symlink_to(node(0))
    node(9).parent.mkdir(); node(9).write_text('900000 1000000')
    for i,size in [(10,64),(11,65)]: put(node(i),' '.join(map(str,range(1000000,1000000+size))))
    subprocess.run([prog,root],check=True,timeout=4)
    print('PASS isolated compat: regular-only verification, exact adjacent light-idle step, 10% bound')


def domain(root, kind, ident, members, regular=None):
    pd=root/f'em/cpu{ident}'
    policy=root/f'c/cpufreq/policy{ident}'
    if pd.exists(): shutil.rmtree(pd)
    put(pd/'cpus',f'{members[0]}-{members[-1]}' if len(members)>1 else members[0])
    put(policy/'related_cpus',' '.join(map(str,members)))
    for i in members: put(root/f'c/cpu{i}/cpu_capacity',1024)
    put(policy/'scaling_available_frequencies',' '.join(map(str,regular or F)))
    if kind=='mw': put(pd/'units','milliWatts')
    else: put(pd/'flags','0x3')
    for i,f in enumerate(F):
        d=pd/f'ps:{f}'
        put(d/'frequency',f); put(d/'cost',COST[i]); put(d/'power',MW[i] if kind=='mw' else MW[i]*1000)
        if kind=='uw': put(d/'inefficient',SKIP[i])
    return pd


def compat(root):
    populate(root)
    prog=build(root)
    def plan():
        j=json.loads(subprocess.check_output([prog,'--energy-plan'],timeout=4))
        assert j['writes'] is False and j['measured'] is False
        return {p['pol']:p for p in j['cpu']}
    orig=plan()
    # Equal power is not rounding evidence on a native uW curve, even if skipped.
    d=root/'em/cpu0/ps:1228800'
    put(d/'power',42141); put(d/'cost',1633)
    for skip in (0,1):
        put(d/'inefficient',skip)
        assert plan()['policy0']['status']=='curve'
    # Compat accepts two or three OPPs; native EM still needs four.
    for size in (2,3):
        domain(root,'mw',0,list(range(6)),F[-size:])
        assert plan()['policy0']['status']=='missing'
    for kind,abi in [('uw','freq_uw'),('mw','freq_mw')]:
        pd=domain(root,kind,0,list(range(6)))
        rows=plan(); x=rows['policy0']
        assert x['status']=='ready', (kind,x)
        assert x['abi']==abi and x['capacity_source']=='cpu_capacity_scaled'
        assert x['inefficient_source']==('computed' if kind=='mw' else 'kernel')
        assert x['em_max_khz']==1000000 and x['usable']==6 and rows['policy6']==orig['policy6']
        assert x['points']==[[f,CAP[i],MW[i]*1000,COST[i],SKIP[i]] for i,f in enumerate(F)]
        assert list(x['reference_khz'].values())==[600000,600000,960000,960000]
        # 900 MHz at the same mW as 960 MHz: only 5.x can quantize this way.
        d=pd/'ps:900000'
        if kind=='uw': put(d/'inefficient',1)
        put(d/'power',130 if kind=='mw' else 130000); put(d/'cost',144444)
        tied=plan()['policy0']
        if kind=='mw':
            assert tied['status']=='ready' and tied['usable']==5, tied
            assert tied['points'][6:8]==[[900000,921,130000,144444,1],[960000,983,130000,135416,0]]
            assert tied['reference_khz']==x['reference_khz']
            put(d/'cost',144443)
            assert plan()['policy0']['status']=='curve'
        else:
            assert tied['status']=='curve'
        put(d/'power',131 if kind=='mw' else 131000); put(d/'cost',145555)
        assert plan()['policy0']['status']=='curve'
        print('PASS',kind,'quantized power, strict cost and monotonicity')
        domain(root,kind,0,list(range(6)),F[:-1])
        row=plan()['policy0']
        assert row['status']=='ready' and row['regular']==8 and row['em_max_khz']==1000000 and row['points']==x['points'][:-1]
        assert max(row['reference_khz'].values())<=960000
        print('PASS',kind,'units/cost/derived capacity, non-adjacent dominance, ties, full max vs regular max, sibling isolation')
        d=pd/'ps:600000'; cap=root/'c/cpu1/cpu_capacity'
        cases=[(d/'frequency',600001),(d/'cost',101665),(d/'cost','18446744073709551616'),
               (d/'power',0),(d/'power',65536 if kind=='mw' else 64000001),
               (d/'performance',614),(d/'performance',''),(cap,512),(cap,0),(cap,1025),(cap,None),
               (pd/'ps:1000000/cost',149999)]
        if kind=='mw':
            cases.extend([(pd/'flags','0x1'),(pd/'units','bogoWatts'),(pd/'units','mW'),
                          (pd/'units',None),(d/'inefficient',0),(d/'cost',101)])
        else:
            cases.extend([(pd/'units','milliWatts'),(pd/'flags','0x5'),(pd/'flags',None),
                          (d/'inefficient',None),(d/'inefficient',1),(d/'inefficient','0\n1')])
        def rejected():
            got=plan(); probe=got['policy0']
            assert probe['status']!='ready' and probe['reference_khz'] is None and probe['abi']=='none' and not probe['points'], probe
            assert got['policy6']==orig['policy6']
        for path,value in cases:
            saved=path.read_bytes() if path.exists() else None
            if value is None: path.unlink()
            else: put(path,value)
            rejected()
            if saved is None: path.unlink()
            else: path.write_bytes(saved)
        for target in (d/'performance',pd/'ps:0001'):
            target.symlink_to(d/'frequency'); rejected(); target.unlink()
        assert plan()['policy0']==row
        print('PASS',kind,len(cases)+2,'rejections: scale, topology, cost, partial/invalid ABI, boost integrity, links')
    probe=root/'em/cpu6/ps:4396800/performance'
    probe.unlink(); assert plan()['policy6']['status']=='curve'
    put(probe,977)
    for n,sets in enumerate(([[0,1,2,3]],[[0,1,2,3],[4,5,6,7]],[[0,1,2,3],[4,5,6],[7]],[[0,1],[2,3,4],[5,6],[7]]),1):
        shutil.rmtree(root/'c/cpufreq');shutil.rmtree(root/'em')
        for k,cpus in enumerate(sets): domain(root,'mw' if k%2 else 'uw',cpus[0],cpus)
        p=plan();assert len(p)==n and all(x['status']=='ready' for x in p.values())
    assert not (root/'m/run').exists() and not (root/'m/powerd.lock').exists()
    print('PASS mixed ABI in 1-4 policies; missing one native performance field is not an older table')

def runtime(root):
    import os, time
    populate(root)
    prog=build(root)
    # Deliberately mix both ABIs and equal peaks. No dependency on index order.
    for kind,ident,members in [('mw',0,list(range(6))),('uw',6,[6,7])]:
        domain(root,kind,ident,members)
        q=root/f'c/cpufreq/policy{ident}'
        put(q/'scaling_min_freq',400000);put(q/'scaling_max_freq',1000000)
    conf=root/'m/powerd.conf'; status=root/'m/run/status'
    def switch(mode):
        put(conf,'INTERVAL=1\nLIMIT_MODE=smart\nCPU_PCT_BIG=100\nCPU_PCT_LITTLE=100\n'
            'WALT_CAP_ENABLED=0\nSCENE_ENABLED=1\nSMART_LEARN=0\nSMART_PASSIVE=1\nSMART_EM='+mode)
    def tick():
        tick.n+=1
        v=f'{tick.n} 0 0 {tick.n*9} 0 0 0 0'
        put(root/'stats','cpu '+v+'\ncpu0 '+v)
    def pair():
        return tuple(int((root/f'c/cpufreq/policy{i}/scaling_max_freq').read_text()) for i in (0,6))
    def wait(mode,ready,selected,target,passive):
        until=time.monotonic()+12; s={}
        while time.monotonic()<until:
            tick(); time.sleep(.14)
            assert proc.poll() is None
            if not status.exists():continue
            s=dict(line.split('=',1) for line in status.read_text().splitlines())
            if (s['em_mode']==mode and int(s['em_ready'])==ready and s['passive_state']==passive and
                int(s['em_candidates'])==ready and int(s['em_selected'])==selected and pair()==target):return s
        raise AssertionError((mode,ready,selected,target,passive,pair(),s))
    tick.n=0;tick();switch('observe')
    proc=subprocess.Popen([prog,'--daemon','--config',conf],env=dict(os.environ,KTU_NO_GETPROP='1'))
    try:
        before=(1000000,1000000)
        s=wait('observe',2,0,before,'model')
        assert s['em_abi_policy0']=='freq_mw' and s['em_abi_policy6']=='freq_uw'
        switch('apply');wait('apply',2,2,(960000,960000),'model')
        switch('off');wait('off',0,0,before,'off')
        (root/'em/cpu0/units').unlink()
        switch('apply');wait('apply',1,1,(1000000,960000),'meter')
        switch('off');wait('off',0,0,before,'off')
        shutil.rmtree(root/'em')
        bat=root/'s/class/power_supply/battery'
        for key,value in [('charge_full',5000000),('charge_counter',3500000),('voltage_now',4000000)]:put(bat/key,value)
        for i in (0,6):put(root/f'c/cpufreq/policy{i}/stats/time_in_state','\n'.join(f'{f} 42' for f in F))
        switch('apply'); wait('apply',0,0,before,'warming')
        switch('off');wait('off',0,0,before,'off')
    finally:
        if proc.poll() is None:proc.terminate()
        proc.wait(timeout=6)
    assert proc.returncode==0 and pair()==before
    print('PASS real daemon on virtual nodes: 5.x + 6.1 observe/apply/off, 1000000 -> 960000 -> 1000000, partial and missing EM fallback, observer-only warmup')

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='emc-') as d: core(Path(d).resolve())
    with tempfile.TemporaryDirectory(prefix='em3-') as d: compat(Path(d).resolve())
    with tempfile.TemporaryDirectory(prefix='emr-') as d: runtime(Path(d).resolve())
