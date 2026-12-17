#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real daemon with synthetic nodes only. No kernel writes or device switches."""
from pathlib import Path
import os, subprocess, time, tempfile
from test_energy_auto import BASE, BOTH, FREE, fixture_build, populate, put


def run(root):
    populate(root)
    (root/'em/cpu6').rename(root/'without6')
    binary=fixture_build(root)
    conf=root/'m/powerd.conf'; status=root/'m/run/status'
    ps=[root/f'c/cpufreq/policy{i}' for i in (0,6)]
    def mode(s):
        put(conf, 'LIMIT_MODE=smart\nINTERVAL=1\nCPU_PCT_BIG=44\nCPU_PCT_LITTLE=60\nWALT_CAP_ENABLED=1\nSCENE_ENABLED=1\nSMART_LEARN=0\nSMART_EM='+s)
    def caps(): return tuple(int((p/'scaling_max_freq').read_text()) for p in ps)
    def walt(): return tuple(map(int,(root/'w').read_text().split()))
    charge=root/'s/class/power_supply/battery/status'
    gpu=root/'s/class/kgsl/kgsl-3d0/gpu_busy_percentage'
    temp=root/'s/class/thermal/thermal_zone0/temp'
    cmd=root/'p/42/cmdline'
    full=caps(); mode('auto'); last=0; i=0
    def cpu():
        nonlocal i
        i+=1; v=f'{i} 0 0 {9*i} 0 0 0 0'
        put(root/'stats','cpu '+v+'\ncpu0 '+v)
    cpu(); task=subprocess.Popen([binary,'--daemon','--config',conf],env=dict(os.environ,KTU_NO_GETPROP='1'))
    def tick():
        nonlocal last
        start=time.monotonic()
        while time.monotonic()-start<5:
            assert task.poll() is None
            if status.exists():
                s=dict(l.split('=',1) for l in status.read_text().splitlines())
                when=int(s['sampled_at_boottime_ms'])
                if when>last:
                    last=when;cpu()
                    print(s['scene'], s['em_reason'], 'auto',s['em_auto_streak'],s['em_auto_applied'],'nodes',caps(),'WALT',walt(),flush=True)
                    return s
            time.sleep(.05)
        raise AssertionError('missing sample')
    def applied():
        for _ in range(10):
            s=tick()
            if int(s['em_auto_streak'])<3:
                assert s['em_auto_applied']=='0'
            if s['em_auto_applied']=='2':
                assert caps()==walt()==BOTH and s['em_reason']=='verified'
                return
        raise AssertionError('automatic caps not confirmed')
    def veto(reason, expected=BASE):
        s=tick();assert s['em_auto_streak']==s['em_auto_applied']=='0' and s['em_reason']==reason, s
        assert caps()==expected and walt()==(FREE if expected==full else expected)
    try:
        applied(); put(charge,'Charging'); veto('power'); put(charge,'Discharging')
        assert tick()['em_auto_streak']=='0'; applied()
        put(gpu,'78 %'); veto('load');put(gpu,'10 %');applied()
        for policy, floor in zip(ps,BOTH): put(policy/'scaling_min_freq',floor)
        s=tick(); assert s['em_reason']=='blocked' and s['em_auto_applied']=='0' and caps()==walt()==BASE
        assert tuple(int((policy/'scaling_min_freq').read_text()) for policy in ps)==BOTH
        for policy, floor in zip(ps,(384000,768000)): put(policy/'scaling_min_freq',floor)
        for _ in range(2):
            s=tick(); assert caps()==walt()==BASE and s['em_auto_applied']=='0', 'floor veto counted as stable evidence'
        applied()
        put(root/'screen/panel/brightness',0)
        s=tick(); assert s['em_reason']=='screen' and s['em_auto_streak']==s['em_auto_applied']=='0'
        put(root/'screen/panel/brightness',100)
        s=tick(); assert s['em_auto_applied']=='0' and s['em_auto_streak']=='0'
        applied()
        print('PASS floor invalidates evidence, screen-off clears auto, wake starts cold')
        put(cmd,'com.test.ban');veto('exempt',full);put(cmd,'com.test.normal');applied()
        print('PASS charge, GPU load, blacklist and clean reacquisition')
        put(temp,44000)
        for _ in range(3):
            s=tick();assert s['smart_state']=='sustained' and s['em_auto_applied']=='0' and s['em_reason']=='thermal',s
            assert all(a<=b for a,b in zip(caps(),BOTH)), 'entering thermal hold raised a confirmed cap'
            assert walt()==caps()
        print('PASS no upward edge or new auto selection on thermal hold')
        put(temp,30000);put(cmd,'com.test.game');veto('exempt',full);put(cmd,'com.test.normal');applied()
        put(ps[0]/'scaling_max_freq',998400)
        for _ in range(2):
            s=tick();assert s['em_auto_applied']=='1' and caps()==(998400,BOTH[1]) and walt()==(FREE[0],BOTH[1]),s
        mode('observe');s=tick();assert s['em_auto_applied']=='0' and caps()==(998400,BASE[1])
        print('PASS external cap not counted, no reclaim; observe restores only own extra clamp')
    finally:
        if task.poll() is None:task.terminate()
        task.wait(timeout=8)
    assert task.returncode==0 and caps()==(998400,full[1]) and walt()==FREE
    print('PASS stop keeps competing policy intact')

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='atg-') as d:run(Path(d).resolve())
