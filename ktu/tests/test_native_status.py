#!/usr/bin/env python3
"""Exercise the shipped native interface, with no live Android/kernel writes."""
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
from zipfile import ZipFile


def run(root, archive):
    for directory in ('bin', 'app', 'run', 'powerd.lock'):
        (root / directory).mkdir()
    with ZipFile(archive) as z:
        (root / 'app/api.sh').write_bytes(z.read('app/api.sh'))
        (root / 'module.prop').write_bytes(z.read('module.prop'))
        assert not any(n.startswith('webroot/') for n in z.namelist())
    (root / 'powerd.conf').write_text('LIMIT_MODE=scene\nWALT_CAP_ENABLED=1\nGPU_CAP_ENABLED=1\nGPU_PCT=70\n')
    (root / 'bin/powerd').write_text('''#!/bin/sh
case "$1" in
  --probe-detail) [ -f "$FIX_ID" ] && cat "$FIX_ID" ;;
  --version) printf 'ktu-1.4.3\\n' ;;
  --capabilities) printf '{"walt_supported":true,"gpu_supported":true}\\n' ;;
  *) exit 42 ;;
esac
''')
    (root / 'bin/powerd').chmod(0o755)
    identity = root / 'identity'
    pid_file = root / 'powerd.lock/pid'
    sample = root / 'run/status'
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    env = dict(os.environ, FIX_ID=str(identity))

    def api(*args):
        return json.loads(sp.check_output(['sh', root/'app/api.sh', *args], text=True, env=env, timeout=5))

    data = {'status_schema':2, 'core_version':'1.4.3', 'state':'game', 'limit_mode':'advanced',
            'writer_pid':441, 'writer_start':5000, 'writer_boot_id':boot,
            'sampled_at_boottime_ms':4001, 'sample_interval_sec':60,
            'last_seen':3801, 'fg':'com.example.old', 'game_pkg':'com.example.old', 'scene':'game',
            'walt_supported':1, 'walt_cap_enabled':1, 'walt_active_clusters':2, 'walt_state':'active',
            'gpu_supported':1, 'gpu_cap_enabled':1, 'gpu_pct':70, 'gpu_state':'active',
            'gpu_current_hz':342000000, 'gpu_cap_hz':826000000, 'cpu_policy0':'1113600 1228800 1555200 yielded',
            'cpu_config_policy0':1862400, 'smart_state':'inactive','smart_alpha':0,'smart_confidence':0,'smart_bucket':-1}

    def write_data(**overrides):
        sample.write_text(''.join(f'{k}={v}\n' for k,v in {**data, **overrides}.items()))

    identity.write_text('441 5000\n')
    pid_file.write_text('441 5000\n')
    write_data()
    live = api('status')
    assert live['configured_mode'] == live['limit_mode'] == 'advanced'
    assert live['runtime_sample'] == 'current' and live['fg'] == 'com.example.old'
    assert live['sample_interval_sec'] == 60 and live['sampled_at_boottime_ms'] == 4001
    assert api('status')['sampled_at_boottime_ms'] == 4001, 'reads must never advance producer time'
    assert live['cpu'] == [{'pol':'policy0','current_khz':1113600,'max_khz':1228800,
                            'target_khz':1555200,'cap_state':'yielded','configured_khz':1862400}]
    (root / 'powerd.conf').write_text('LIMIT_MODE=smart\nSCENE_ENABLED=1\n')
    write_data(limit_mode='smart', smart_state='moderate', smart_alpha=550, smart_confidence=800, smart_bucket=6,
               smart_cpu_pct=12, smart_cpu_peak_pct=97, smart_gpu_pct=-1, smart_soc_mc=52000,
               smart_cpu_weighted_pct=36, smart_cpu_psi_pct=20, smart_sample_ms=3200,
               smart_skin_mc=152000, smart_learning=0, smart_reduced_policies=2,
               em_mode='observe', em_ready=1, em_candidates=1, em_selected=0,
               passive_state='paired', passive_windows=4, passive_system_uw=1440000,
               passive_pair='0 400000 800000 1440000 1728000')
    smart = api('status')
    assert (smart['em_mode'],smart['em_ready'],smart['em_candidates'],smart['em_selected']) == ('observe',1,1,0)
    assert smart['passive_state']=='paired' and smart['passive_system_uw']==1440000
    assert smart['passive_pair']==dict(policy=0,low_khz=400000,high_khz=800000,low_system_uw=1440000,high_system_uw=1728000)
    for bad in ('2 300000 200000 1440000 1728000','99 10000 12000 1440000 1728000', '2 10000 12000 0 1', 'a 1 2 3 4'):
        write_data(passive_state='paired',passive_windows=4,passive_pair=bad)
        assert api('status')['passive_pair'] is None
    assert smart['configured_mode'] == smart['limit_mode'] == 'smart'
    assert smart['smart_state'] == 'moderate' and smart['smart_alpha'] == 550
    for key, expected in {'smart_cpu_pct':12, 'smart_cpu_peak_pct':97, 'smart_gpu_pct':-1,
                          'smart_soc_mc':52000, 'smart_skin_mc':-1, 'smart_learning':0,
                          'smart_reduced_policies':2}.items():
        assert smart[key] == expected, (key, smart[key])
    assert smart['cpu'][0]['configured_khz'] == 1862400
    assert (smart['smart_cpu_weighted_pct'], smart['smart_cpu_psi_pct'], smart['smart_sample_ms']) == (36, 20, 3200)
    write_data(limit_mode='smart', smart_cpu_weighted_pct='012', smart_cpu_psi_pct=101, smart_sample_ms=5000)
    bad = api('status')
    assert (bad['smart_cpu_weighted_pct'], bad['smart_cpu_psi_pct'], bad['smart_sample_ms']) == (-1, -1, 0)
    write_data(limit_mode='smart', em_mode='compat', em_ready=0, em_candidates=0, em_selected=0,
               em_reason='selected', em_streak=3, compat_ready=2, compat_candidates=1, compat_selected=1,
               passive_state='guard', passive_windows=0, passive_recent_uw=1230000, passive_age_sec=45)
    row=api('status')
    assert (row['em_mode'],row['em_reason'],row['em_streak'])==('compat','selected',3)
    assert (row['compat_ready'],row['compat_candidates'],row['compat_selected'])==(2,1,1)
    assert (row['passive_recent_uw'],row['passive_age_sec'])==(1230000,45)
    write_data(limit_mode='smart', em_mode='observe', em_reason='invalid', passive_state='table',
               passive_windows=0,passive_recent_uw=1230000,passive_age_sec=301)
    row=api('status')
    assert row['em_reason']=='' and row['passive_state']=='table' and row['passive_recent_uw']==-1
    print('PASS compatibility telemetry: separate counts, stale history and invalid reason filtering')
    for count in range(4):
        applied = int(count == 3)
        write_data(limit_mode='smart', em_mode='auto', em_ready=1, em_candidates=int(count>0), em_selected=applied,
                   em_reason='verified' if applied else 'stabilizing', em_streak=3,
                   em_auto_streak=count, em_auto_applied=applied)
        row=api('status')
        assert row.get('em_mode')=='auto' and row.get('em_auto_streak')==count, row
        assert row['em_auto_applied']==applied and row['em_reason']==('verified' if applied else 'stabilizing')
    write_data(limit_mode='smart',em_mode='auto',em_auto_streak=4,em_auto_applied=9)
    assert api('status')['em_auto_streak']==-1 and api('status')['em_auto_applied']==-1
    print('PASS auto telemetry: observation streak, applied count, bad counters rejected')
    (root / 'powerd.conf').write_text('LIMIT_MODE=scene\nWALT_CAP_ENABLED=1\nGPU_CAP_ENABLED=1\nGPU_PCT=70\n')
    write_data()

    def assert_not_displayed(expected):
        status = api('status')
        assert status['runtime_sample'] == expected, status
        assert status['state'] == expected and status['sampled_at_boottime_ms'] == 0
        assert status['limit_mode'] == status['fg'] == status['scene'] == status['gpu_result'] == ''
        assert status['cpu'] == [] and status['gpu_current_hz'] == status['gpu_cap_hz'] == 0
        assert status['smart_state'] == '' and status['smart_cpu_pct'] == status['smart_learning'] == -1
        assert status['smart_cpu_weighted_pct'] == status['smart_cpu_psi_pct'] == -1
        assert status['smart_sample_ms'] == 0
        assert status['em_mode'] == '' and status['em_ready'] == status['em_candidates'] == status['em_selected'] == -1
        assert status['walt_active_clusters'] == 0 and status['walt_supported'] is True
        assert api('mode_get')['mode'] == ''

    for bad in ({'writer_pid':440}, {'writer_start':4000}, {'writer_boot_id':'wrong-boot'},
                {'status_schema':1}, {'sampled_at_boottime_ms':0}, {'sample_interval_sec':61}):
        write_data(**bad)
        assert_not_displayed('waiting')
    write_data()
    pid_file.write_text('442 5000\n')
    assert_not_displayed('waiting')
    identity.unlink()
    assert_not_displayed('stopped')
    (root / 'powerd.conf').write_text('LIMIT_MODE=off\n')
    stopped = api('status')
    assert stopped['configured_mode'] == stopped['limit_mode'] == 'off'
    assert stopped['runtime_sample'] == 'stopped' and not stopped['cpu']
    print('PASS native telemetry: repeated reads, writer PID/start/boot validation, restart/wait, stop vs off, exact CPU units')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='ktu-native-status-') as tmp:
        run(Path(tmp), Path(sys.argv[1]).resolve())
