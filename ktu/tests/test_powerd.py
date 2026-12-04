#!/usr/bin/env python3
"""Exercise real core lifecycle on entirely synthetic cpufreq/WALT nodes."""
import json
import os
from pathlib import Path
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


def run_fixture(root, archive=None):
    cpu, walt, fg = root / 'cpu', root / 'walt', root / 'topapp.txt'
    mod = root / 'module dir'
    (mod / 'bin').mkdir(parents=True)
    prog = mod / 'bin/powerd'
    defs = {'KTU_CPU_ROOT': cpu, 'KTU_WALT_CAP_NODE': walt, 'KTU_FG_PUSH': fg, 'KTU_FG_PUSH_ALT': fg}
    compiler = shlex.split(os.environ.get('CC', 'cc'))
    sp.run(compiler + ['-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter'] +
           [f'-D{k}="{p}"' for k, p in defs.items()] + ['-o', str(prog)] +
           [str(ROOT / f'src/{name}.c') for name in ('ktuned_powerd', 'walt_cap', 'device_info')], check=True)
    assert sp.check_output([prog, '--version'], text=True).strip() == 'ktu-1.4.1'
    if archive:
        (mod / 'webroot').mkdir()
        with zipfile.ZipFile(archive) as z:
            for name in ('webroot/api.sh', 'powerd.sh', 'module.prop'):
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
        (p / 'scaling_governor').write_text('walt\n')
    walt.write_text('2147483647 2147483647\n')
    (mod / 'games.txt').write_text('com.test.game\n')
    config = mod / 'powerd.conf'
    fg.write_text('com.test.daily\n')
    policy = ('INTERVAL=1\nCPU_PCT_BIG=60\nCPU_PCT_LITTLE=60\nSCENE_ENABLED=1\n'
              'SCENE_STATIC_PCT=75\nSCENE_INTERACTIVE_PCT=75\nWALT_CAP_ENABLED=1\n')

    def write_mode(mode):
        path = config.with_suffix('.new')
        path.write_text(policy + f'LIMIT_MODE={mode}\n')
        os.replace(path, config)

    def apply_cmd(*args, check=True):
        return sp.run([prog, *args, '--config', config], capture_output=True, text=True, check=check, timeout=26)

    def pair():
        return tuple(int((p / 'scaling_max_freq').read_text()) for p in (low, high))

    def vector():
        return tuple(map(int, walt.read_text().split()))

    def read_status():
        return dict(line.split('=', 1) for line in (mod / 'run/status').read_text().splitlines())

    def api():
        return json.loads(sp.check_output(['sh', mod / 'webroot/api.sh', 'status'], text=True))

    children = []
    if archive:
        assert api()['alive'] == 0
    try:
        write_mode('advanced')
        daemon = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(daemon)
        wait_until(lambda: pair() == (800000, 1200000) and vector() == pair(), daemon)
        assert apply_cmd('--probe').stdout.strip() == str(daemon.pid)
        assert apply_cmd('--daemon', check=False).returncode != 0
        assert apply_cmd('--once', check=False).returncode != 0
        assert read_status()['limit_mode'] == 'advanced'
        if archive:
            assert api()['alive'] == 1 and api()['fg'] == 'com.test.daily'
        print('PASS core: advanced applies ordinary ceilings and WALT; duplicate writers rejected')

        write_mode('basic')
        wait_until(lambda: pair() == (1200000, 1600000) and vector() == pair() and
                   read_status()['limit_mode'] == 'basic', daemon)
        fg.write_text('com.test.game\n')
        wait_until(lambda: pair() == (2000000, 3000000) and vector() == (2147483647,)*2 and
                   read_status()['game_pkg'] == 'com.test.game', daemon)
        if archive:
            assert api()['state'] == 'game' and api()['game_pkg'] == 'com.test.game'
        print('PASS core: basic ceiling; game returns both caps and publishes legacy status')

        fg.write_text('com.test.daily\n')
        wait_until(lambda: vector() == (1200000, 1600000), daemon)
        (high / 'scaling_max_freq').write_text('1000000\n')
        wait_until(lambda: vector() == (1200000, 2147483647), daemon)
        assert pair() == (1200000, 1000000)
        write_mode('off')
        assert daemon.wait(8) == 0
        assert pair() == (2000000, 1000000) and vector() == (2147483647,)*2
        assert read_status()['state'] == 'stopped'
        if archive:
            assert api()['alive'] == 0 and api()['limit_mode'] == 'off'
        apply_cmd('--daemon')
        assert apply_cmd('--probe', check=False).returncode == 1
        assert pair() == (2000000, 1000000) and vector() == (2147483647,)*2
        print('PASS core: runtime off and startup off keep external limits; WALT restored')

        write_mode('basic')
        fg.write_text('com.test.daily\n')
        first = sp.Popen([prog, '--daemon', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(first)
        wait_until(lambda: apply_cmd('--probe', check=False).stdout.strip() == str(first.pid), first)
        second = sp.Popen([prog, 'restart', '--config', config], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        children.append(second)
        wait_until(lambda: apply_cmd('--probe', check=False).stdout.strip() == str(second.pid), second)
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
    finally:
        for p in children:
            if p.poll() is None:
                p.terminate()
                p.wait(6)


if __name__ == '__main__':
    archive = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
    with tempfile.TemporaryDirectory(prefix='ktu-core-test-') as path:
        run_fixture(Path(path), archive)
