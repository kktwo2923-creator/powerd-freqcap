#!/usr/bin/env python3
"""End-to-end: missing EM, real static daemon logic, private synthetic roots only."""
from test_energy import build, populate, put
from pathlib import Path
import json, os, subprocess, tempfile, time, shutil


def run(root):
    populate(root)
    shutil.rmtree(root/'em')
    binary=build(root)
    low, high=(root/f'c/cpufreq/policy{i}' for i in (0,6))
    conf=root/'m/powerd.conf'
    state=root/'m/run/status'
    def mode(m):
        put(conf, 'INTERVAL=1\nLIMIT_MODE=smart\nCPU_PCT_BIG=44\nCPU_PCT_LITTLE=60\n'
                  'WALT_CAP_ENABLED=1\nSCENE_ENABLED=1\nSMART_LEARN=0\nSMART_PASSIVE=0\nSMART_EM='+m)
    def preview():
        return json.loads(subprocess.check_output([binary,'--energy-plan','--config',conf]))
    mode('observe')
    plan=preview()
    assert not plan['ready'] and all(p['status']=='missing' and not p['points'] for p in plan['cpu'])
    assert set(plan.get('compat_khz',{}))=={'policy0','policy6'},'Missing EM and no verified frequency preview'
    assert 4608000 not in plan['compat_khz']['policy6']
    assert 4396800 == plan['compat_khz']['policy6'][-1]
    assert not plan['measured'] and not plan['writes']
    table=low/'scaling_available_frequencies'
    saved=table.read_text().strip()
    put(table, saved+' 384000')
    assert 'policy0' not in preview()['compat_khz']
    put(table,saved)
    def feed():
        feed.i+=1
        v=f'{feed.i} 0 0 {9*feed.i} 0 0 0 0'
        put(root/'stats','cpu '+v+'\ncpu0 '+v)
    feed.i=0; feed()
    def caps():return tuple(int((p/'scaling_max_freq').read_text()) for p in (low,high))
    def vector():return tuple(map(int,(root/'w').read_text().split()))
    baseline=(1324800,1632000); compat=(1228800,1497600); full=caps()
    task=subprocess.Popen([binary,'--daemon','--config',conf],env=dict(os.environ,KTU_NO_GETPROP='1'))
    def wait(m, expected, cc, chosen, why=None, minimum=0):
        end=time.monotonic()+12; s={}
        while time.monotonic()<end:
            feed();time.sleep(.15);assert task.poll() is None
            if not state.exists(): continue
            s=dict(x.split('=',1) for x in state.read_text().splitlines())
            if (s['em_mode']==m and caps()==expected and s['em_ready']=='0' and s['em_candidates']=='0' and s['em_selected']=='0'
                    and int(s['compat_candidates'])==cc and int(s['compat_selected'])==chosen
                    and (not why or s['em_reason']==why) and int(s['sampled_at_boottime_ms'])>=minimum): return s
        raise AssertionError((m,expected,caps(),cc,chosen,why,s))
    try:
        s=wait('observe',baseline,2,0,'observe');assert vector()==baseline
        assert s['compat_ready']=='2' and s['em_streak']=='3'
        mode('apply');wait('apply',baseline,0,0,'no_model')
        mode('compat');wait('compat',baseline,0,0,'warming')
        s=wait('compat',compat,2,2,'selected'); assert vector()==compat
        wait('compat',compat,2,2,'selected',int(s['sampled_at_boottime_ms'])+2000)
        put(low/'scaling_min_freq',1228800);wait('compat',(1324800,1497600),2,1)
        assert int((low/'scaling_min_freq').read_text())==1228800
        put(low/'scaling_min_freq',384000);wait('compat',compat,2,2)
        put(table,saved+' 384000');wait('compat',(1324800,1497600),1,1)
        put(table,saved);wait('compat',compat,2,2)
        put(root/'s/class/power_supply/battery/status','Charging');wait('compat',baseline,0,0,'power')
        put(root/'s/class/power_supply/battery/status','Discharging');wait('compat',compat,2,2)
        put(root/'p/42/cmdline','com.test.game');wait('compat',full,0,0,'exempt');assert vector()==(2147483647,)*2
        put(root/'p/42/cmdline','com.test.normal');wait('compat',compat,2,2)
        mode('off');wait('off',baseline,0,0,'off');assert vector()==baseline
    finally:
        if task.poll() is None: task.terminate()
        task.wait(timeout=6)
    assert task.returncode==0 and caps()==full
    print('PASS no EM: observe candidates only / native no-op / explicit compat one step / no ratchet / floor / bad table / charging / game / off / restoration')

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='fc4-') as tmp: run(Path(tmp).resolve())
