#!/usr/bin/env python3
"""Exercise real core lifecycle on entirely synthetic cpufreq/WALT nodes."""
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess as sp
import sys
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def wait_until(fn, proc=None, seconds=8):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            if fn():
                return
        except (OSError, ValueError):
            pass
        if proc is not None and proc.poll() is not None:
            raise AssertionError(f'daemon exited with {proc.returncode}')
        time.sleep(.05)
    raise AssertionError('timed out waiting for expected fixture state')


def run_fixture(root, archive=None, asynchronous=False):
    cpu, walt, fg = root / 'cpu', root / 'walt', root / 'topapp.txt'
    native_fg = root / 'native-foreground.txt'
    mod = root / 'module dir'
    (mod / 'bin').mkdir(parents=True)
    prog = mod / 'bin/powerd'
    gpu = root / 'sys/class/kgsl/kgsl-3d0'
    defs = {'KTU_FIXTURE_EM_ROOT': root / 'empty_em',
            'KTU_CPU_ROOT': cpu, 'KTU_WALT_CAP_NODE': walt, 'KTU_FG_PUSH': fg, 'KTU_FG_PUSH_ALT': fg,
            'KTU_FG_APP': native_fg, 'KTU_GPU_SYSFS_ROOT': root / 'sys',
            'KTU_SMART_SYSFS_ROOT': root / 'sys', 'KTU_SMART_PROC_STAT': root / 'proc.stat',
            'KTU_TOP_APP_PROCS': root / 'top-app.procs', 'KTU_TOP_APP_TASKS': root / 'top-app.tasks',
            'KTU_TOP_APP_PROC_ROOT': root / 'proc', 'KTU_BACKLIGHT_ROOT': root / 'backlight',
            'KTU_DRM_ROOT': root / 'drm', 'KTU_GAME_CGROUP2_ROOT': root / 'unified',
            'KTU_GAME_FREEZER_ROOT': root / 'freezer'}
    brightness = root / 'backlight/panel/brightness'
    brightness.parent.mkdir(parents=True)
    brightness.write_text('100\n')
    compiler = shlex.split(os.environ.get('CC', 'cc'))
    sp.run(compiler + ['-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter'] +
           [f'-D{k}="{p}"' for k, p in defs.items()] + ['-o', str(prog)] +
           [str(ROOT / f'src/{name}.c') for name in ('ktuned_powerd', 'walt_cap', 'gpu_cap', 'device_info', 'app_policy', 'smart_policy', 'smart_sample', 'game_presence', 'energy_plan', 'power_observe')], check=True)
    header = (ROOT / 'src/version.h').read_text()
    expected_version = re.search(r'^#define KTU_VERSION "([^"\n]+)"$', header, re.M)[1]
    expected_code = int(re.search(r'^#define KTU_VERSION_CODE (\d+)$', header, re.M)[1])
    assert sp.check_output([prog, '--version'], text=True).strip() == f'ktu-{expected_version}'
    if archive:
        (mod / 'app').mkdir()
        with zipfile.ZipFile(archive) as z:
            props = dict(line.split('=', 1) for line in z.read('module.prop').decode().splitlines() if '=' in line)
            assert props['id'] == 'powerd_freqcap'
            assert props['version'] == f'v{expected_version}' and int(props['versionCode']) == expected_code
            for name in ('app/api.sh', 'powerd.sh', 'module.prop'):
                (mod / name).write_bytes(z.read(name))
    (cpu / 'cpufreq').mkdir(parents=True)
    (cpu / 'possible').write_text('0-7\n')
    for i in range(8):
        p = cpu / f'cpu{i}'
        (p / 'topology').mkdir(parents=True)
        (p / 'topology/cluster_id').write_text('0\n' if i < 6 else '1\n')
        (p / 'cpu_capacity').write_text('762\n' if i < 6 else '1024\n')
    low, high = [cpu / 'cpufreq' / f'policy{i}' for i in (0, 6)]
    for p, cpus, maxfreq in ((low, '0 1 2 3 4 5', 2000000), (high, '6 7', 3000000)):
        p.mkdir()
        (p / 'related_cpus').write_text(cpus + '\n')
        (p / 'scaling_available_frequencies').write_text('400000 800000 1000000 1200000 1600000 2000000 ' + str(maxfreq) + '\n')
        (p / 'scaling_min_freq').write_text('400000\n')
        (p / 'scaling_max_freq').write_text(f'{maxfreq}\n')
        (p / 'scaling_cur_freq').write_text('400000\n' if p==low else '1000000\n')
        (p / 'scaling_governor').write_text('walt\n')
    walt.write_text('2147483647 2147483647\n')
    gpu.mkdir(parents=True)
    gpu_table = [900000000, 700000000, 600000000, 450000000, 300000000]
    for name, value in {'gpu_available_frequencies': ' '.join(map(str, gpu_table)), 'gpuclk': '450000000',
                        'max_pwrlevel': '0', 'min_pwrlevel': '4', 'thermal_pwrlevel': '0',
                        'num_pwrlevels': '5', 'max_gpuclk': '900000000'}.items():
        (gpu / name).write_text(value + '\n')
    gpu_max = gpu / 'max_pwrlevel'

    def gpu_value():
        return gpu_table[int(gpu_max.read_text())]
    (mod / 'games.txt').write_text('com.test.game\n')
    config = mod / 'powerd.conf'
    fg.write_text('com.test.daily\n')
    policy = ('INTERVAL=1\nCPU_PCT_BIG=60\nCPU_PCT_LITTLE=60\nSCENE_ENABLED=1\n'
              'SCENE_STATIC_PCT=75\nSCENE_INTERACTIVE_PCT=75\nWALT_CAP_ENABLED=1\n'
              'GPU_PCT=70\nFG_IGNORE_PKGS=com.test.ignore\n')

    def write_mode(mode, gpu_enabled=False):
        path = config.with_suffix('.new')
        path.write_text(policy + f'LIMIT_MODE={mode}\n' + ('GPU_CAP_ENABLED=1\n' if gpu_enabled else ''))
        os.replace(path, config)

    def apply_cmd(*args, check=True):
        return sp.run([prog, *args, '--config', config], capture_output=True, text=True, check=check, timeout=26)

    def pair():
        return tuple(int((p / 'scaling_max_freq').read_text()) for p in (low, high))

    def vector():
        return tuple(map(int, walt.read_text().split()))

    def read_status():
        return dict(line.split('=', 1) for line in (mod / 'run/status').read_text().splitlines())

    def api_cmd(*args, check=True):
        return sp.run(['sh', mod / 'app/api.sh', *args], text=True, capture_output=True,
                      check=check, timeout=16)

    def api(command='status'):
        return json.loads(api_cmd(command).stdout)

    daemon_env = None
    if asynchronous:
        shim = root / 'async-cpufreq.so'
        sp.run(compiler + ['-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror', '-o', str(shim),
                           str(ROOT / 'tests/async_cpufreq.c'), '-ldl'], check=True)
        daemon_env = dict(os.environ, LD_PRELOAD=str(shim), KTU_TEST_ASYNC_CPU_ROOT=str(cpu))

    children = []
    write_mode('advanced')
    if archive:
        stopped = api()
        assert stopped['alive'] == 0 and stopped['walt_supported'] is True
        assert stopped['runtime_sample'] == 'stopped' and stopped['configured_mode'] == 'advanced'
        assert stopped['limit_mode'] == '' and stopped['cpu'] == []
        assert stopped['sampled_at_boottime_ms'] == 0 and stopped['module_version_code'] == expected_code
        assert stopped['gpu_supported'] is True and stopped['gpu_requested'] is False
        assert stopped['walt_state'] == stopped['gpu_state'] == 'stopped'
        before = config.read_bytes(), config.stat().st_mtime_ns
        assert api('conf_get')['WALT_CAP_ENABLED'] == '1'
        features = api('conf_get')
        assert features['SMART_EM'] == 'off' and features['SMART_PASSIVE'] == '0'
        assert api_cmd('conf_set','SMART_PASSIVE','apply',check=False).returncode != 0
        plan = api('energy_plan')
        assert plan['ready'] == 0 and plan['measured'] is False and not plan['writes']
        assert all(v['status'] == 'missing' and v['reference_khz'] is None for v in plan['cpu'])
        assert api_cmd('conf_set', 'SMART_EM', '1', check=False).returncode != 0
        assert (config.read_bytes(), config.stat().st_mtime_ns) == before
        assert api('mode_get')['configured_mode'] == 'advanced'
        assert api('conf_get')['GPU_PCT'] == '70' and api('conf_get')['GPU_CAP_ENABLED'] == '0'
        for key, value in (('GPU_CAP_ENABLED', '2'), ('GPU_PCT', '101'), ('GPU_PCT', '0'), ('GPU_PCT', 'nan')):
            assert api_cmd('conf_set', key, value, check=False).returncode != 0
        for obsolete in ('AUX_ENABLED', 'FAS_MODE', 'CPU_GOVERNOR', 'TOP_SHAVE'):
            assert obsolete not in api('conf_get')
            assert api_cmd('conf_set', obsolete, '1', check=False).returncode != 0
        assert (config.read_bytes(), config.stat().st_mtime_ns) == before
    try:
        write_mode('advanced')
        # Binder-free API checks above can outlast the 15 s legacy TTL on
        # Android shells. Publish the fixture at startup, as the test expects.
        fg.write_text('com.test.daily\n')
        daemon = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL,
                          stderr=sp.DEVNULL, env=daemon_env)
        children.append(daemon)
        try:
            wait_until(lambda: pair() == (1200000, 1600000) and vector() == pair() and
                       read_status()['walt_state'] == 'active', daemon, seconds=4 if asynchronous else 8)
        except AssertionError:
            print(f'CPU={pair()}, WALT={vector()}, state={read_status()}', file=sys.stderr)
            print((mod / 'powerd.log').read_text(), file=sys.stderr)
            raise
        if asynchronous:
            assert (mod / 'powerd.log').read_text().count('WALT high_perf cap: 同步上限') == 1
            print('PASS async CPU QoS: old immediate readback is not adopted; delayed target drives WALT')
            apply_cmd('--stop')
            assert daemon.wait(5) == 0
            assert pair() == (2000000, 3000000) and vector() == (2147483647,)*2
            return
        assert apply_cmd('--probe').stdout.strip() == str(daemon.pid)
        assert apply_cmd('--daemon', check=False).returncode != 0
        assert apply_cmd('--once', check=False).returncode != 0
        assert read_status()['limit_mode'] == 'advanced'
        assert gpu_value() == 900000000 and read_status()['gpu_state'] == 'disabled'
        assert not (mod / 'powerd.gpu-ledger').exists()
        if archive:
            state = api()
            assert state['alive'] == 1 and state['fg'] == 'com.test.daily'
            assert state['status_schema'] == 2 and state['runtime_sample'] == 'current'
            assert state['core_version'] == expected_version and state['sample_interval_sec'] == 1
            assert abs(state['sampled_at_boottime_ms'] - int(time.clock_gettime(time.CLOCK_BOOTTIME)*1000)) < 3000
            assert state['cpu'] == [
                {'pol':'policy0','current_khz':400000,'max_khz':1200000,'target_khz':1200000,'configured_khz':1200000,'cap_state':'active'},
                {'pol':'policy6','current_khz':1000000,'max_khz':1600000,'target_khz':1600000,'configured_khz':1600000,'cap_state':'active'},
            ]
            assert state['pid'] == str(daemon.pid)
            pid,start = apply_cmd('--probe-detail').stdout.split()
            assert [pid,start] == [read_status()['writer_pid'],read_status()['writer_start']]
            assert (mod/'powerd.lock/pid').read_text().split() == [pid,start]
            assert state['fg_src'] == 'freqcap_accessibility'
            assert state['walt_requested'] is True and state['walt_state'] == 'active'
            assert state['walt_active_clusters'] == 2
            assert state['walt_supported'] is True and state['walt_reason'] == 'none'
            assert state['gpu_current_hz'] == 450000000 and state['gpu_cap_hz'] == 900000000
            all_clusters = api('clusters')
            assert all_clusters['gpu'] == {'supported': True, 'backend': 'kgsl', 'max_hz': 900000000,
                                           'frequencies_hz': [300000000, 450000000, 600000000, 700000000, 900000000]}
            clusters = all_clusters['cpu']
            assert [(p['pol'], p['key'], p['pct']) for p in clusters] == [
                ('policy0', 'little', 60), ('policy6', 'big', 60),
            ]
            assert api_cmd('conf_set', 'WALT_CAP_ENABLED', '0').stdout.strip() == 'OK'
            assert api('conf_get')['WALT_CAP_ENABLED'] == '0'
            wait_until(lambda: api()['walt_state'] == 'disabled', daemon)
            assert vector() == (2147483647,)*2 and pair() == (1200000, 1600000)
            assert api()['walt_requested'] is False
            assert api_cmd('conf_set', 'WALT_CAP_ENABLED', '1').stdout.strip() == 'OK'
            wait_until(lambda: api()['walt_state'] == 'active', daemon)
            assert api()['pid'] == str(daemon.pid) and vector() == pair()
            print('PASS UI API: supported config only, exact cluster keys, verified WALT state without restart', flush=True)
        print('PASS core: advanced applies ordinary ceilings and WALT; duplicate writers rejected', flush=True)

        if archive:
            assert api_cmd('conf_set', 'GPU_CAP_ENABLED', '1').stdout.strip() == 'OK'
        else:
            write_mode('advanced', gpu_enabled=True)
        wait_until(lambda: read_status()['gpu_state'] == 'active' and gpu_value() == 600000000, daemon)
        if archive:
            state = api()
            assert state['gpu_requested'] is True and state['gpu_state'] == 'active'
            assert (state['gpu_current_hz'], state['gpu_cap_hz']) == (450000000, 600000000)
            assert api_cmd('conf_set', 'GPU_PCT', '80').stdout.strip() == 'OK'
            wait_until(lambda: api()['gpu_state'] == 'active' and api()['gpu_cap_hz'] == 700000000, daemon)
            assert api_cmd('conf_set', 'GPU_PCT', '70').stdout.strip() == 'OK'
            wait_until(lambda: api()['gpu_state'] == 'active' and api()['gpu_cap_hz'] == 600000000, daemon)
        assert (gpu / 'min_pwrlevel').read_text() == '4\n'
        assert (gpu / 'thermal_pwrlevel').read_text() == '0\n'
        assert (gpu / 'max_gpuclk').read_text() == '900000000\n'
        print('PASS GPU: writes only max_pwrlevel, verifies readback, independent of CPU scene multiplier')

        # Real device topology: an ordinary app, the persistent call UI and WebView helpers.
        procs, tasks = root/'top-app.procs', root/'top-app.tasks'
        for pid, name in ((71, 'com.test.daily  '), (72, 'com.android.incallui'),
                          (73, 'com.google.android.webview:sandboxed_process0'),
                          (74, 'com.oplus.ttsaccessibilityengine:tts'), (75, 'com.test.other')):
            proc = root/'proc'/str(pid)
            proc.mkdir(parents=True)
            (proc/'cmdline').write_bytes(name.encode() + b'\0')
        procs.write_text('72\n73\n74\n71\n')
        tasks.write_text('75\n')
        fg.write_text('com.test.game\n')  # A compatibility hint must not mask the live cpuset.
        allowed_caps = (2000000, 3000000)
        daily_caps = (1200000, 1600000)
        def confirmed_game():
            s = read_status()
            return (s['fg'], s['scene'], s['fg_src'], pair(), vector(), gpu_value()) == (
                'com.test.game', 'game', 'freqcap_accessibility', allowed_caps, (2147483647,)*2, 900000000)
        def cpuset_daily():
            s = read_status()
            return (s['fg'], s['fg_src'], pair(), vector(), gpu_value()) == (
                'com.test.daily', 'top_app_cpuset', daily_caps, daily_caps, 600000000)
        def publish_game():
            temp = native_fg.with_suffix('.new')
            temp.write_text('com.test.game\n')
            os.replace(temp, native_fg)

        publish_game()
        wait_until(confirmed_game, daemon)
        native_fg.unlink()  # Explicit disable / unbind.
        wait_until(cpuset_daily, daemon)
        publish_game()
        wait_until(confirmed_game, daemon)
        old = time.time() - 6
        os.utime(native_fg, (old, old))  # Forced process death with no cleanup callback.
        wait_until(cpuset_daily, daemon)
        publish_game()  # A new process/binding can resume without touching the daemon.
        wait_until(confirmed_game, daemon)
        assert apply_cmd('--probe').stdout.strip() == str(daemon.pid)
        print('PASS foreground recovery: stale hint -> cpuset -> fresh game hint; exact CPU/GPU/WALT readbacks, same daemon')

        # The game is still running under a focused chat window; the true
        # foreground stays chat and must not be falsified to keep exemption.
        bg_proc = root / 'proc/76'
        bg_proc.mkdir()
        bg_stat = bg_proc / 'stat'
        bg_adj = bg_proc / 'oom_score_adj'
        bg_cmd = bg_proc / 'cmdline'
        bg_cgroup = bg_proc / 'cgroup'
        healthy_stat = '76 (game ) worker) S ' + '0 ' * 18 + '10076 0\n'
        bg_cmd.write_bytes(b'com.test.game\0')
        bg_stat.write_text(healthy_stat)
        bg_adj.write_text('100\n')
        native_fg.unlink()

        def running_background():
            s = read_status()
            return (s['fg'], s['fg_src'], s['scene'], s['game_pkg'], pair(), vector(), gpu_value()) == (
                'com.test.daily', 'top_app_cpuset', 'game', 'com.test.game',
                allowed_caps, (2147483647,)*2, 900000000)

        def verify_background():
            wait_until(running_background, daemon, seconds=6)
            if archive:
                s = api()
                assert (s['fg'], s['game_pkg'], s['pid']) == ('com.test.daily', 'com.test.game', str(daemon.pid))
                assert all(c['target_khz'] == 0 and c['cap_state'] == 'idle' for c in s['cpu'])

        def verify_no_background():
            wait_until(lambda: cpuset_daily() and read_status()['game_pkg'] == '', daemon, seconds=6)

        try:
            verify_background()
        except AssertionError as e:
            raise AssertionError(f'still-running game lost exemption to small-window focus: {read_status()}') from e
        bg_adj.write_text('900\n')
        verify_no_background()
        bg_adj.write_text('899\n')
        verify_background()
        events = root / 'unified/apps/uid_10123/pid_76/cgroup.events'
        events.parent.mkdir(parents=True)
        events.write_text('populated 1\nfrozen 1\n')
        bg_cgroup.write_text('0::/apps/uid_10123/pid_76\n')
        verify_no_background()
        events.write_text('populated 1\nfrozen 0\n')
        verify_background()
        freezer = root / 'freezer/fixture/freezer.state'
        freezer.parent.mkdir(parents=True)
        freezer.write_text('FREEZING\n')
        bg_cgroup.write_text('4:freezer:/fixture\n')
        verify_no_background()
        freezer.write_text('THAWED\n')
        verify_background()

        # Reused name/PID must supply a new valid identity; no cached success.
        bg_stat.write_text(healthy_stat.replace(') S ', ') T '))
        verify_no_background()
        bg_stat.write_text(healthy_stat.replace(' S 0 ', ' S x ', 1))
        bg_cmd.write_bytes(b'com.test.game:remote\0')
        procs.write_text('76\n')
        wait_until(lambda: (s := read_status())['fg'] == 'com.test.game' and
                   s['fg_src'] == 'top_app_cpuset' and not s['game_pkg'] and s['scene'] == 'interactive', daemon)
        procs.write_text('71\n72\n73\n74\n')
        verify_no_background()
        bg_cmd.write_bytes(b'com.test.game\0')
        bg_stat.write_text(healthy_stat.replace('10076 ', '20076 '))
        verify_background()
        overrides = mod / 'app_policies.tsv'
        overrides.write_text('com.test.game\tunknown_strategy\n')
        verify_no_background()
        overrides.write_text('com.test.game\tblacklist\n')
        verify_no_background()  # A blacklist entry remains foreground-only.
        overrides.unlink()
        verify_background()
        brightness.write_text('0\n')
        wait_until(lambda: (s := read_status())['screen'] == 'off' and
                   s['scene'] == 'static' and not s['game_pkg'], daemon, seconds=6)
        brightness.write_text('100\n')
        verify_background()
        shutil.rmtree(bg_proc)
        verify_no_background()
        print('PASS background exemption: separate focus/game, cached/frozen/auxiliary rejected, policy/lockscreen/exit respected')
        procs.write_text('71\n72\n75\n')
        wait_until(lambda: read_status()['fg'] == '' and read_status()['scene'] == 'unknown', daemon)
        procs.unlink()
        wait_until(lambda: read_status()['fg'] == 'com.test.other' and
                   read_status()['fg_src'] == 'top_app_cpuset', daemon)
        tasks.unlink()
        fg.write_text('com.test.daily\n')
        wait_until(lambda: read_status()['fg'] == 'com.test.daily' and
                   read_status()['fg_src'] == 'freqcap_accessibility', daemon)
        print('PASS foreground: native hint expiry/disable, real cpuset despite helper and old game, true ambiguity, tasks and legacy fallback')

        if archive:
            assert api_cmd('mode_set', 'smart').stdout.strip() == 'OK'
            wait_until(lambda: api()['limit_mode'] == 'smart', daemon)
            smart_state = api()
            assert smart_state['configured_mode'] == 'smart'
            assert smart_state['smart_state'] == 'waiting' and smart_state['smart_cpu_pct'] == -1
            assert all(row['target_khz'] <= row['configured_khz'] for row in smart_state['cpu'])
            assert api('conf_get')['SMART_LEARN'] == '1'
            for request in ('observe', 'apply', 'compat', 'auto', 'observe', 'off'):
                assert api_cmd('conf_set', 'SMART_EM', request).stdout.strip() == 'OK'
                assert api('conf_get')['SMART_EM'] == request
                wait_until(lambda: read_status()['em_mode'] == request, daemon)
                seen = api()
                assert seen['em_mode'] == request and seen['pid'] == str(daemon.pid)
                assert (seen['em_ready'], seen['em_candidates'], seen['em_selected']) == (0, 0, 0)
                assert pair() == (1200000, 1600000) and vector() == pair()
            print('PASS EM: missing model, config validation and hot reload on same daemon')
            assert api_cmd('conf_set','SMART_LEARN','2',check=False).returncode != 0
            assert api_cmd('conf_set','SMART_LEARN','0').stdout.strip() == 'OK'
            wait_until(lambda: read_status()['smart_learning'] == '0', daemon)
            assert api()['smart_learning'] == 0 and api()['pid'] == str(daemon.pid)
            assert api_cmd('conf_set','SMART_LEARN','1').stdout.strip() == 'OK'
            wait_until(lambda: read_status()['smart_learning'] == '1', daemon)
            assert api_cmd('mode_set', 'basic').stdout.strip() == 'OK'
            assert api('conf_get')['SCENE_ENABLED'] == '1'
            assert api('mode_get')['configured_mode'] == 'basic'
        else:
            write_mode('basic', gpu_enabled=True)
        wait_until(lambda: pair() == (1200000, 1600000) and vector() == pair() and
                   read_status()['limit_mode'] == 'basic', daemon)
        if archive:
            assert api('mode_get')['mode'] == 'basic'
            assert api()['pid'] == str(daemon.pid)
        assert gpu_value() == 600000000
        fg.write_text('com.test.game\n')
        wait_until(lambda: (s := read_status())['fg'] == 'com.test.game' and not s['game_pkg'] and
                   pair() == daily_caps and vector() == daily_caps and gpu_value() == 600000000, daemon)
        native_fg.write_text('com.test.game\n')
        wait_until(lambda: pair() == (2000000, 3000000) and vector() == (2147483647,)*2 and
                   read_status()['game_pkg'] == 'com.test.game' and gpu_value() == 900000000, daemon)
        if archive:
            state = api()
            assert state['state'] == 'game' and state['game_pkg'] == 'com.test.game'
            assert state['walt_requested'] is True and state['walt_state'] == 'idle'
            assert state['walt_active_clusters'] == 0 and state['walt_reason'] == 'scene_exempt'
            assert state['gpu_state'] == 'idle' and state['gpu_cap_hz'] == 900000000
        native_fg.unlink()
        fg.write_text('com.test.daily\n')
        wait_until(lambda: gpu_value() == 600000000, daemon)
        fg.write_text('com.test.ignore\n')
        wait_until(lambda: read_status()['scene'] == 'blacklist' and gpu_value() == 900000000, daemon)
        print('PASS core: game and ignored app return owned caps and publish the reason')

        fg.write_text('com.test.daily\n')
        wait_until(lambda: vector() == (1200000, 1600000) and gpu_value() == 600000000, daemon)
        if archive:
            assert api_cmd('conf_set', 'GPU_CAP_ENABLED', '0').stdout.strip() == 'OK'
            wait_until(lambda: api()['gpu_state'] == 'disabled' and gpu_value() == 900000000, daemon)
            assert api_cmd('conf_set', 'GPU_CAP_ENABLED', '1').stdout.strip() == 'OK'
            wait_until(lambda: api()['gpu_state'] == 'active' and gpu_value() == 600000000, daemon)
        # Preserve competing limits, even across ordinary foreground switches.
        gpu_max.write_text('1\n')
        wait_until(lambda: read_status()['gpu_state'] == 'yielded', daemon)
        fg.write_text('com.test.other\n')
        wait_until(lambda: read_status()['fg'] == 'com.test.other', daemon)
        assert gpu_value() == 700000000 and read_status()['gpu_state'] == 'yielded'
        (high / 'scaling_max_freq').write_text('1000000\n')
        wait_until(lambda: vector() == (1200000, 2147483647), daemon)
        assert pair() == (1200000, 1000000)
        if archive:
            by_pol = {row['pol']: row for row in api()['cpu']}
            assert by_pol['policy6']['max_khz'] == 1000000 and by_pol['policy6']['target_khz'] == 1600000
            assert by_pol['policy6']['cap_state'] == 'yielded'
        if archive:
            assert api_cmd('mode_set', 'off').stdout.strip() == 'OK'
        else:
            write_mode('off', gpu_enabled=True)
        assert daemon.wait(8) == 0
        assert gpu_value() == 700000000 and read_status()['gpu_state'] == 'stopped'
        assert pair() == (2000000, 1000000) and vector() == (2147483647,)*2
        assert read_status()['state'] == 'stopped'
        if archive:
            state = api()
            assert state['alive'] == 0 and state['limit_mode'] == 'off'
            assert state['runtime_sample'] == 'stopped' and state['configured_mode'] == 'off'
            assert state['cpu'] == [] and state['gpu_current_hz'] == 0
            assert state['walt_requested'] is True and state['walt_state'] == 'stopped'
        apply_cmd('--daemon')
        assert apply_cmd('--probe', check=False).returncode == 1
        assert pair() == (2000000, 1000000) and vector() == (2147483647,)*2
        print('PASS core: runtime off and startup off keep external limits; WALT restored')

        fg.write_text('com.test.daily\n')
        if archive:
            assert api_cmd('mode_set', 'basic').stdout.strip() == 'OK'
            wait_until(lambda: api()['alive'] == 1 and api()['limit_mode'] == 'basic')
            first_pid = api()['pid']
            time.sleep(1.1)
            assert api()['pid'] == first_pid  # No delayed stop may kill the new daemon.
        else:
            write_mode('basic')
            first = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
            children.append(first)
            wait_until(lambda: apply_cmd('--probe', check=False).stdout.strip() == str(first.pid), first)
        second = sp.Popen([prog, 'restart', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(second)
        wait_until(lambda: apply_cmd('--probe', check=False).stdout.strip() == str(second.pid), second)
        if not archive:
            assert first.wait(5) == 0
        apply_cmd('stop')
        assert second.wait(5) == 0
        assert pair() == (2000000, 1000000) and vector() == (2147483647,)*2
        assert apply_cmd('--status').stdout.strip() == 'stopped'
        assert not (mod / 'powerd.lock/pid').exists()
        for p in (low, high):
            assert (p / 'scaling_min_freq').read_text() == '400000\n'
            assert (p / 'scaling_governor').read_text() == 'walt\n'
        print('PASS core: restart swaps verified instance; stop restores owned caps without min/governor changes')

        # Device with the same CPU topology but no WALT cap file (e.g. Dimensity).
        walt.unlink()
        fg.write_text('com.test.daily\n')
        gpu_max.write_text('0\n')
        write_mode('basic', gpu_enabled=True)
        assert json.loads(apply_cmd('--capabilities').stdout) == {'walt_supported': False, 'gpu_supported': True}
        if archive:
            state = api()
            assert state['walt_requested'] is True and state['walt_supported'] is False
            assert state['walt_state'] == 'unsupported'
        no_walt = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(no_walt)
        wait_until(lambda: read_status()['walt_supported'] == '0' and read_status()['walt_state'] == 'unsupported' and
                   read_status()['gpu_state'] == 'active' and gpu_value() == 600000000, no_walt)
        if archive: assert api()['walt_state'] == 'unsupported' and api()['gpu_state'] == 'active'
        apply_cmd('--stop')
        assert no_walt.wait(5) == 0 and not walt.exists() and gpu_value() == 900000000
        print('PASS capabilities: no WALT file hides WALT when running or stopped; GPU can still operate')
        # Use the same policy reader as the daemon, not a shell imitation.
        original_games = (mod / 'games.txt').read_bytes()
        settings = policy + ('LIMIT_MODE=advanced\nGPU_CAP_ENABLED=1\nSCENE_READING_PCT=55\n'
                             'SCENE_MEDIA_PKGS="com.test.game;com.test.movie" # old preferred scene\n'
                             'SCENE_SOCIAL_PKGS=com.test.game com.test.movie\n')
        config.write_text(settings)
        fg.write_text('com.test.game\n')
        publish_game()
        overrides = mod / 'app_policies.tsv'

        def read_policies():
            return (api('app_policies_get') if archive else json.loads(apply_cmd('--app-policies').stdout))['policies']

        def set_policy(pkg, key):
            if archive:
                assert api_cmd('app_policy_set', pkg, key).stdout.strip() == 'OK'
            else:
                rows = overrides.read_text().splitlines() if overrides.exists() else []
                tmp = overrides.with_suffix('.new')
                tmp.write_text(''.join(row+'\n' for row in rows if row.partition('\t')[0] != pkg) + f'{pkg}\t{key}\n')
                os.replace(tmp, overrides)

        assert read_policies() == {'com.test.game': 'game', 'com.test.movie': 'media'}
        if archive:
            for pkg, key in (('com..bad','game'), ('x','game'), ('com.good\ncom.bad','game'), ('com.ok','unknown')):
                assert api_cmd('app_policy_set',pkg,key,check=False).returncode != 0
            assert not overrides.exists()
            for command in ('ds_get','ds_state','ds_set','ds_add','ds_del'):
                assert api_cmd(command,check=False).returncode != 0
        runner = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(runner)
        wait_until(lambda: read_status()['scene'] == 'game' and gpu_value() == 900000000, runner)
        set_policy('com.test.game','reading')
        assert read_policies()['com.test.game'] == 'reading'
        wait_until(lambda: read_status()['scene'] == 'reading' and gpu_value() == 600000000, runner)
        assert apply_cmd('--probe').stdout.strip() == str(runner.pid)
        set_policy('com.test.game','default')
        assert 'com.test.game' not in read_policies()
        wait_until(lambda: read_status()['scene'] == 'interactive', runner)
        assert (mod / 'games.txt').read_bytes() == original_games and config.read_text() == settings
        assert overrides.read_text().splitlines().count('com.test.game\tdefault') == 1
        direct = json.loads(apply_cmd('--app-policies').stdout)
        assert direct['supports_blacklist'] is True
        if archive: assert api('app_policies_get')['supports_blacklist'] is True
        walt.write_text('2147483647 2147483647\n')
        # The next process will re-probe WALT, which the earlier isolated no-WALT case removed.
        apply_cmd('--stop')
        assert runner.wait(5) == 0
        runner = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(runner)
        wait_until(lambda: pair() == (1200000, 1000000) and gpu_value() == 600000000 and
                   vector() == (1200000, 2147483647), runner)
        set_policy('com.test.game','blacklist')
        assert read_policies()['com.test.game'] == 'blacklist'  # Explicit choice wins over inherited games and video.
        wait_until(lambda: read_status()['scene'] == 'blacklist' and not read_status()['game_pkg'] and
                   pair() == (2000000, 1000000) and vector() == (2147483647,)*2 and gpu_value() == 900000000, runner)
        if archive:
            assert api_cmd('mode_set','smart').stdout.strip() == 'OK'
            wait_until(lambda: read_status()['smart_state'] == 'exempt', runner)
            assert api()['scene'] == 'blacklist' and api()['smart_state'] == 'exempt'
            assert api_cmd('mode_set','advanced').stdout.strip() == 'OK'
            wait_until(lambda: read_status()['limit_mode'] == 'advanced', runner)
        native_fg.unlink()
        fg.write_text('com.test.daily\n')
        wait_until(lambda: pair() == (1200000, 1000000) and gpu_value() == 600000000, runner)
        fg.write_text('com.test.game\n')
        wait_until(lambda: read_status()['scene'] == 'blacklist' and gpu_value() == 900000000, runner)
        set_policy('com.test.game','default')
        wait_until(lambda: read_status()['scene'] == 'interactive' and gpu_value() == 600000000, runner)
        print('PASS blacklist: explicit override, CPU/GPU/WALT release with external cap preserved, both modes, app exit and removal')
        long_pkg = 'com.' + 'a'*246 + '.long'
        assert len(long_pkg)==255
        set_policy(long_pkg,'game')
        native_fg.write_text(long_pkg+'\n')
        wait_until(lambda: read_status()['game_pkg'] == long_pkg and gpu_value() == 900000000, runner)
        assert read_policies()[long_pkg] == 'game'
        native_fg.unlink()
        set_policy('com.test.ignore','game')
        fg.write_text('com.test.ignore\n')
        wait_until(lambda: read_status()['scene'] == 'blacklist', runner)
        set_policy('com.test.future','camera')
        assert read_policies()['com.test.future'] == 'camera'
        if archive:
            jobs = [sp.Popen(['sh', mod/'app/api.sh','app_policy_set',f'com.parallel.app{i}','music'],
                             stdout=sp.PIPE, stderr=sp.PIPE, text=True) for i in range(8)]
            for child in jobs:
                out, err = child.communicate(timeout=15)
                assert child.returncode==0 and out.strip()=='OK', (out,err)
            saved = read_policies()
            assert all(saved[f'com.parallel.app{i}']=='music' for i in range(8))
        # An unreadable policy snapshot is not a successful reset. The daemon
        # preserves its last valid snapshot rather than reverting all apps.
        fg.write_text('com.test.future\n')
        wait_until(lambda: read_status()['scene'] == 'camera', runner)
        good = overrides.read_bytes()
        overrides.with_suffix('.new').write_bytes(good+b'com.test.bad\tbogus\n')
        os.replace(overrides.with_suffix('.new'),overrides)
        assert apply_cmd('--app-policies',check=False).returncode != 0
        wait_until(lambda: '应用策略读取失败' in (mod/'powerd.log').read_text(), runner)
        assert read_status()['scene'] == 'camera'
        apply_cmd('--stop')
        assert runner.wait(5) == 0
        print('PASS per-app strategy: legacy precedence, exact override/reset, live CPU/GPU scene, concurrent API, failed snapshot')

    finally:
        # Also covers daemon processes started by the API rather than Popen.
        if apply_cmd('--probe', check=False).returncode == 0:
            apply_cmd('--stop', check=False)
        for p in children:
            if p.poll() is None:
                p.terminate()
                p.wait(6)


if __name__ == '__main__':
    asynchronous = '--async-cpu' in sys.argv[1:]
    args = [p for p in sys.argv[1:] if p != '--async-cpu']
    archive = Path(args[0]).resolve() if args else None
    if not asynchronous:
        with tempfile.TemporaryDirectory(prefix='ktu-core-test-') as path:
            run_fixture(Path(path), archive)
    with tempfile.TemporaryDirectory(prefix='ktu-async-cpu-test-') as path:
        run_fixture(Path(path), asynchronous=True)
