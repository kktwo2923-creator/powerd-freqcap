#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Captured modern hardware model + synthetic runtime. No live actuator paths."""
from pathlib import Path
import hashlib
import json
import os
import shlex
import subprocess as sp
import sys
import tempfile
import time

KTU = Path(__file__).resolve().parents[1]
FIXTURE = KTU / 'tests/fixtures/PLK110.em'


def put(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + '.new')
    tmp.write_text(str(text) + '\n')
    tmp.replace(path)


def populate(root):
    for block in FIXTURE.read_text().strip().split('pd ')[1:]:
        ident, mask, flags, cpus, regular, *states = block.strip().splitlines()
        pd = root/'em'/('cpu' + ident)
        policy = root/'c/cpufreq'/('policy' + ident)
        put(pd/'cpus', mask)
        put(pd/'flags', flags)
        put(policy/'related_cpus', cpus)
        put(policy/'scaling_available_frequencies', regular + ' ')
        for name, value in [('scaling_max_freq', max(map(int, regular.split()))),
                            ('scaling_min_freq', min(map(int, regular.split()))),
                            ('scaling_cur_freq', 998400 if ident == '0' else 1017600),
                            ('scaling_governor', 'walt')]:
            put(policy/name, value)
        for line in states:
            name, *values = line.split()
            for field, value in zip(['frequency','performance','cost','power','inefficient'], values, strict=True):
                put(pd/name/field, value)
    for cpu in range(8):
        base = root/'c'/f'cpu{cpu}'
        put(base/'cpu_capacity',762 if cpu < 6 else 1024)
        put(base/'topology/cluster_id',0 if cpu < 6 else 1)
    put(root/'c/possible','0-7')
    put(root/'w','2147483647 2147483647')
    put(root/'screen/panel/brightness',100)
    put(root/'s/class/thermal/thermal_zone0/type','skin-test')
    put(root/'s/class/thermal/thermal_zone0/temp',30000)
    put(root/'s/class/power_supply/battery/status','Discharging')
    put(root/'s/class/power_supply/battery/capacity',70)
    put(root/'s/class/kgsl/kgsl-3d0/gpu_busy_percentage','10 %')
    put(root/'m/games.txt','com.test.game')
    put(root/'m/app_policies.tsv','com.test.ban\tblacklist')
    put(root/'top','42')
    put(root/'p/42/cmdline','com.test.normal')


def build(root):
    binary = root/'m/bin/powerd'
    binary.parent.mkdir(parents=True)
    # Keep all paths short enough for the daemon's policy path fields.
    overrides = dict(CPU_ROOT='c',WALT_CAP_NODE='w',GPU_SYSFS_ROOT='s',SMART_SYSFS_ROOT='s',
                     SMART_PROC_STAT='stats',FG_PUSH='na',FG_PUSH_ALT='no',FG_APP='private',
                     TOP_APP_PROCS='top',TOP_APP_TASKS='tasks',TOP_APP_PROC_ROOT='p',
                     BACKLIGHT_ROOT='screen',DRM_ROOT='drm',GAME_CGROUP2_ROOT='unified',
                     GAME_FREEZER_ROOT='freezer', FIXTURE_EM_ROOT='em')
    flags = [f'-DKTU_{k}="{root/v}"' for k,v in overrides.items()]
    sp.run(shlex.split(os.environ.get('CC','cc')) + ['-O2','-Wall','-Wextra','-Werror',
           '-Wno-unused-parameter',*flags,'-o',binary,*sorted((KTU/'src').glob('*.c'))],check=True)
    return binary


def check_plan(root, binary):
    def plan():
        return json.loads(sp.check_output([binary,'--energy-plan'],timeout=4))
    def snapshot():
        return {p.relative_to(root):(p.stat().st_mtime_ns,hashlib.sha256(p.read_bytes()).hexdigest())
                for p in root.rglob('*') if p.is_file()}
    before = snapshot()
    p = plan()
    assert p['ready'] == 2 and p['writes'] is False and p['measured'] is False and p['configured']=='off', p
    for row, expected in zip(p['cpu'], [(28,26,[1228800,2227200,2899200,3187200]),
                                         (27,27,[1862400,2880000,3398400,4185600])],strict=True):
        assert (row['regular'],row['usable'],list(row['reference_khz'].values())) == expected
        assert set(row['reference_khz'].values()) <= {t[0] for t in row['points'] if not t[4]}
    assert [v[0] for v in p['cpu'][0]['points'] if v[4]] == [384000,537600]
    assert max(v[0] for v in p['cpu'][1]['points']) == 4396800
    for args in [('--energy-plan','--once'),('--daemon','--energy-plan'),('--energy-plan','--config'),
                 ('--energy-plan','--stop'),('--energy-plan','--config','--restart'),('--energy-bad',)]:
        assert sp.run([binary,*args],timeout=3).returncode == 2
    assert before == snapshot() and not (root/'m/run').exists() and not (root/'m/powerd.lock').exists()
    print('PASS read-only preview: 55 regular, 53 eligible, 2 boost excluded; no lock, no config or sysfs changes')
    print('reference kHz:', [list(c['reference_khz'].values()) for c in p['cpu']])
    if '--json' in sys.argv:
        print('PLAN', json.dumps(p,separators=(',',':')))
    pd = root/'em/cpu0'
    sample = pd/'ps:1324800'
    table = root/'c/cpufreq/policy0/scaling_available_frequencies'
    t = table.read_text().strip()
    cases = [(pd/'flags',n) for n in ['0x0','0x4','0x5','0x7','0xff','0x1\n0x3','0x1\0']]
    cases += [(pd/'cpus',n) for n in ['0-6','6-7','0-4','1-5','0-5,3','0-5,','0-65','0-5a','00-4,5,5']]
    cases += [(sample/'power',n) for n in ['-10','0','64000001','33garbage','42\n43','0'*128,'9999999999999999999999999']]
    cases += [(sample/'performance',0),(sample/'cost',1),(sample/'inefficient',2),
              (sample/'frequency',1296000),(sample/'power',None),(pd/'ps:3628800/inefficient',1),
              (table,t+' 384000'),(table,t+' 4608000'),(table,t+'a'), (table,''),
              (table,' '.join(str(x*10000) for x in range(1,70)))]
    for path, value in cases:
        saved = path.read_bytes()
        if value is None: path.unlink()
        else: put(path, value)
        got = plan()
        by_id = {row['pol']:row for row in got['cpu']}
        assert got['ready']==1 and by_id['policy6']==p['cpu'][1], (path.name,value)
        if 'policy0' in by_id:
            assert by_id['policy0']['reference_khz'] is None and not by_id['policy0']['points']
        else:
            assert path==table and value==''  # No discoverable nonzero maximum.
        path.write_bytes(saved)
    node = sample/'power'
    node.rename(pd/'copy')
    node.symlink_to(pd/'copy')
    assert plan()['ready'] == 1
    node.unlink()
    (pd/'copy').rename(node)
    put(table,' '.join(reversed(t.split())))
    assert plan()==p
    put(table,t)
    (root/'em').rename(root/'off')
    assert plan()['ready']==0
    (root/'off').rename(root/'em')
    assert plan()==p
    print(f'PASS {len(cases)+2} invalid/missing/symlink cases; ordered and reversed frequency sets agree')


def check_runtime(root, binary):
    low,high = (root/f'c/cpufreq/policy{i}' for i in (0,6))
    conf = root/'m/powerd.conf'
    def mode(setting):
        put(conf, 'INTERVAL=1\nLIMIT_MODE=smart\nCPU_PCT_BIG=44\nCPU_PCT_LITTLE=60\n'
            'WALT_CAP_ENABLED=1\nSCENE_ENABLED=1\nSMART_LEARN=0\nSMART_EM='+setting)
    def cpu(pct):
        cpu.t += 1
        cpu.busy += pct
        counters = f'{cpu.busy} 0 0 {cpu.t*100-cpu.busy} 0 0 0 0'
        put(root/'stats','cpu '+counters+'\ncpu0 '+counters)
    cpu.t = cpu.busy = 0
    cpu(10)
    mode('off')
    state = root/'m/run/status'
    def data():
        return dict(line.split('=',1) for line in state.read_text().splitlines())
    def maximum():
        return tuple(int((p/'scaling_max_freq').read_text()) for p in [low,high])
    def walt():
        return tuple(map(int,(root/'w').read_text().split()))
    original = maximum()
    baseline = (1324800,1632000)
    trimmed = (1228800,1632000)
    def until(predicate, label, pct=10, seconds=9):
        end = time.monotonic()+seconds
        while time.monotonic()<end:
            cpu(pct)
            assert task.poll() is None
            if state.is_file():
                s = data()
                if predicate(s): return s
            time.sleep(.12)
        print((root/'m/powerd.log').read_text()[-1800:])
        raise AssertionError((label,maximum(),walt(),data()))
    def current(s,mode,counts,expected):
        return (s['em_mode']==mode and tuple(int(s[k]) for k in ('em_ready','em_candidates','em_selected'))==counts
                and s['smart_state']=='light_idle' and maximum()==expected and walt()==expected)
    task = sp.Popen([binary,'--daemon','--config',conf],env=dict(os.environ,KTU_NO_GETPROP='1'))
    try:
        until(lambda s:current(s,'off',(0,0,0),baseline),'baseline')
        mode('observe')
        until(lambda s:current(s,'observe',(2,1,0),baseline),'observe')
        assert data()['em_policy0']=='1228800 0'
        mode('apply')
        until(lambda s:current(s,'apply',(2,0,0),baseline),'initial hold')
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'apply')
        first=int(data()['sampled_at_boottime_ms'])
        until(lambda s:current(s,'apply',(2,1,1),trimmed) and int(s['sampled_at_boottime_ms'])-first>=2050,'no ratchet')
        print('PASS smart runtime: off 1324800/1632000 -> observe candidate 1228800 only -> apply 1228800/1632000 incl. WALT, no ratchet')
        put(root/'s/class/thermal/thermal_zone0/temp',44000)
        until(lambda s:s['smart_state']=='sustained' and maximum()[0]<=trimmed[0] and walt()==maximum(),'thermal')
        put(root/'s/class/thermal/thermal_zone0/temp',30000)
        put(root/'p/42/cmdline','com.test.game')
        until(lambda s:s['scene']=='game' and s['em_selected']=='0' and maximum()==original and walt()==(2147483647,)*2,'game')
        put(root/'p/42/cmdline','com.test.ban')
        until(lambda s:s['scene']=='blacklist' and s['em_candidates']=='0' and maximum()==original,'blacklist')
        put(root/'p/42/cmdline','com.test.normal')
        put(low/'scaling_min_freq',1228800)
        until(lambda s:current(s,'apply',(2,1,0),baseline),'floor')
        assert int((low/'scaling_min_freq').read_text())==1228800
        put(low/'scaling_min_freq',384000)
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'floor released')
        put(root/'s/class/power_supply/battery/status','Charging')
        until(lambda s:current(s,'apply',(2,0,0),baseline),'charging veto')
        put(root/'s/class/power_supply/battery/status','Discharging')
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'resumed')
        put(root/'s/class/kgsl/kgsl-3d0/gpu_busy_percentage','bad')
        until(lambda s:current(s,'apply',(2,0,0),baseline) and s['smart_gpu_pct']=='-1','gpu missing')
        put(root/'s/class/kgsl/kgsl-3d0/gpu_busy_percentage','10 %')
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'resumed')
        (root/'top').unlink()
        until(lambda s:s['scene']=='unknown' and s['em_candidates']=='0' and maximum()==baseline,'unknown foreground')
        put(root/'top','42')
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'identified')
        put(root/'screen/panel/brightness',0)
        until(lambda s:s['screen']=='off' and s['em_candidates']=='0' and s['em_selected']=='0','sleep')
        put(root/'screen/panel/brightness',100)
        until(lambda s:s['screen']=='on' and s['em_selected']=='0','wake')
        put(root/'s/class/thermal/thermal_zone0/temp','unknown')
        until(lambda s:s['smart_skin_mc']=='-1' and s['em_selected']=='0' and s['em_candidates']=='0','missing temperature')
        put(root/'s/class/thermal/thermal_zone0/temp',30000)
        until(lambda s:current(s,'apply',(2,1,1),trimmed),'recovered',seconds=14)
        print('PASS ambiguous foreground, re-identification, sleep, wake, missing temperature, clean re-entry')
        until(lambda s:int(s['smart_cpu_peak_pct'])>60 and s['em_selected']=='0' and maximum()[0]>=baseline[0], 'load',96)
        put(low/'scaling_max_freq',998400)
        until(lambda s:s['cpu_policy0'].endswith('yielded') and walt()[0]==2147483647 and maximum()[0]==998400,'external')
        mode('off')
        until(lambda s:s['em_mode']=='off' and maximum()[0]==998400,'off')
        print('PASS thermal hold, game/blacklist release, minimum floor, charge, missing GPU, load, external cap, hot disable')
    finally:
        if task.poll() is None: task.terminate()
        try: task.wait(5)
        except sp.TimeoutExpired:
            task.kill(); task.wait(); raise
    assert task.returncode==0 and maximum()==(998400,original[1]) and walt()==(2147483647,)*2
    assert [int((p/'scaling_min_freq').read_text()) for p in (low,high)]==[384000,768000]
    assert all((p/'scaling_governor').read_text()=='walt\n' for p in (low,high))
    print('PASS exit: preserve external 998400, restore policy6 and WALT, minimum and governor unchanged')


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='fcem-') as tmp:
        work = Path(tmp).resolve()
        assert len(str(work)) < 99 and str(work) != '/'
        populate(work)
        prog = build(work)
        check_plan(work, prog)
        if '--plan-only' not in sys.argv: check_runtime(work,prog)
