#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the real auto daemon one published sample at a time, on fixtures only."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import time

from test_energy import build, populate, put

BASE = (1324800, 1632000)
NATIVE = (1228800, 1632000)
BOTH = (1228800, 1497600)
FREE = (2147483647, 2147483647)


def fixture_build(root):
    # build() redirects all samplers and actuators. Also isolate daemon identity
    # and device metadata: KTU_NO_GETPROP alone still reads soc0 and cmdline.
    put(root/'boot', 'ea91ef3b-7cae-4965-aea9-1dd7c9e15374')
    put(root/'stat', '1 (powerd) S ' + '0 '*18 + '1234')
    shim = root/'identity.c'
    put(shim, r'''
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
struct device_info;
int __real_device_info_read(const char *, int, struct device_info *);
int __wrap_device_info_read(const char *root, int props, struct device_info *d) {
    return __real_device_info_read(FIX, 0, d);
}
ssize_t __wrap_readlink(const char *path, char *buf, size_t n) {
    const char exe[] = FIX "/m/bin/powerd";
    if (strcmp(path, "/proc/self/exe") || n < sizeof exe) return -1;
    memcpy(buf, exe, sizeof exe - 1);
    return sizeof exe - 1;
}
int __real_open(const char *, int, ...);
int __wrap_open(const char *path, int flags, ...) {
    if (!strcmp(path, "/proc/sys/kernel/random/boot_id")) path = FIX "/boot";
    else if (!strncmp(path, "/proc/", 6)) {
        char stat[64];
        snprintf(stat, sizeof stat, "/proc/%ld/stat", (long)getpid());
        if (strcmp(path, stat)) return -1;
        path = FIX "/stat";
    }
    if (strncmp(path, FIX "/", sizeof FIX)) return -1;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        int mode = va_arg(ap, int);
        va_end(ap);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}
''')
    cc = os.environ.get('CC', 'cc')
    try:
        os.environ['CC'] = cc + ' ' + shlex.join([
            str(shim), f'-DFIX="{root}"', '-Wl,--wrap=open,--wrap=readlink,--wrap=device_info_read'])
        return build(root)
    finally:
        os.environ['CC'] = cc


def run(root):
    populate(root)
    (root/'em/cpu6').rename(root/'saved6')
    binary = fixture_build(root)
    conf = root/'m/powerd.conf'
    status = root/'m/run/status'
    policies = [root/f'c/cpufreq/policy{i}' for i in (0, 6)]

    def mode(setting):
        put(conf, 'INTERVAL=1\nLIMIT_MODE=smart\nCPU_PCT_BIG=44\nCPU_PCT_LITTLE=60\n'
                  'WALT_CAP_ENABLED=1\nSCENE_ENABLED=1\nSMART_LEARN=0\nSMART_PASSIVE=0\nSMART_EM='+setting)

    def caps():
        return tuple(int((p/'scaling_max_freq').read_text()) for p in policies)

    def walt():
        return tuple(map(int, (root/'w').read_text().split()))

    def feed(i):
        v = f'{i} 0 0 {9*i} 0 0 0 0'
        put(root/'stats', 'cpu '+v+'\ncpu0 '+v)

    full = caps()
    mode('observe')
    feed(1)
    task = subprocess.Popen([binary, '--daemon', '--config', conf],
                            env=dict(os.environ, KTU_NO_GETPROP='1'))
    last = 0
    count = 1

    def tick():
        nonlocal last, count
        end = time.monotonic() + 5
        while time.monotonic() < end:
            assert task.poll() is None, ('daemon exited', task.returncode)
            if status.exists():
                s = dict(line.split('=', 1) for line in status.read_text().splitlines())
                now = int(s['sampled_at_boottime_ms'])
                if now > last:
                    last = now
                    count += 1
                    feed(count)
                    return s
            time.sleep(.08)
        raise AssertionError(('no new sample', last, caps(), walt()))

    watched = [p/'scaling_max_freq' for p in policies] + [root/'w']
    previous = {}

    def check(setting, gate, expected=BASE, candidates=(0, 0), selected=(0, 0),
              streak=0, ready=1, fg='com.test.normal', scene='interactive'):
        s = tick()
        want = dict(em_mode=setting, em_streak=gate, em_candidates=candidates[0],
                    compat_candidates=candidates[1], em_selected=selected[0],
                    compat_selected=selected[1], em_ready=ready, fg=fg, scene=scene)
        if setting == 'auto':
            want.update(em_auto_streak=streak, em_auto_applied=sum(selected))
            if streak in (1, 2): want['em_reason'] = 'stabilizing'
            if sum(selected): want['em_reason'] = 'verified'
        diff = {k: (v, s.get(k)) for k, v in want.items() if str(v) != s.get(k)}
        nodes = caps(), walt()
        assert not diff and nodes == (expected, FREE if scene == 'game' else expected), (
            'expected/actual', diff, 'expected CPU', expected, 'CPU/WALT', nodes, s['em_reason'])
        # Unchanged end values alone could conceal a write followed by a rollback.
        for path, value in zip(watched, (*nodes[0], nodes[1]), strict=True):
            stamp = path.stat().st_mtime_ns
            if path in previous and previous[path][0] == value:
                assert previous[path][1] == stamp, ('unexpected rewrite', path, setting, gate, streak)
            previous[path] = value, stamp

    def series(ready, candidates, applied, fg='com.test.normal'):
        # The third gate sample is also the first comparable candidate, not a selection.
        for i in (1, 2):
            check('auto', i, ready=ready, fg=fg)
        for i in (1, 2):
            check('auto', 3, candidates=candidates, streak=i, ready=ready, fg=fg)
        check('auto', 3, applied, candidates, candidates, 3, ready, fg)

    try:
        # The initial publication seeds the synthetic CPU counters.
        check('observe', 0)
        for gate in (1, 2):
            check('observe', gate)
        for _ in range(3):
            check('observe', 3, candidates=(1, 1))
        print('PASS observe: three mixed candidate samples, no extra CPU/WALT cap')

        mode('auto')
        series(1, (1, 1), BOTH)
        check('auto', 3, BOTH, (1, 1), (1, 1), 3)
        # Lose only the compatibility table. Its history must restart without
        # disturbing the native cap or borrowing the native cluster's streak.
        table = policies[1]/'scaling_available_frequencies'
        saved = table.read_text()
        table.unlink()
        check('auto', 3, NATIVE, (1, 0), (1, 0), 3)
        put(table, saved.strip())
        for _ in range(2):
            check('auto', 3, NATIVE, (1, 1), (1, 0), 3)
        check('auto', 3, BOTH, (1, 1), (1, 1), 3)
        print('PASS mixed: native + compat, independent recovery, no ratchet')

        put(root/'p/42/cmdline', 'com.test.other')
        series(1, (1, 1), BOTH, 'com.test.other')
        put(root/'p/42/cmdline', 'com.test.game')
        check('auto', 0, full, fg='com.test.game', scene='game')
        print('PASS same-scene foreground reset, game releases CPU/WALT')

        put(root/'p/42/cmdline', 'com.test.normal')
        mode('off')
        check('off', 0, ready=0)
        (root/'em').rename(root/'saved')
        mode('auto')
        series(0, (0, 2), BOTH)
        check('auto', 3, BOTH, (0, 2), (0, 2), 3, 0)
        mode('off')
        check('off', 0, ready=0)
        print('PASS no EM: two compat selections, hot disable restores SMART')

        (root/'saved').rename(root/'em')
        (root/'saved6').rename(root/'em/cpu6')
        mode('auto')
        series(2, (1, 0), NATIVE)
        check('auto', 3, NATIVE, (1, 0), (1, 0), 3, 2)
        print('PASS all native: no compat fallback on a model with no native step')
    finally:
        if task.poll() is None:
            task.terminate()
        try:
            task.wait(timeout=5)
        except subprocess.TimeoutExpired:
            task.kill()
            task.wait()
            raise
    assert task.returncode == 0 and caps() == full and walt() == FREE, (task.returncode, caps(), walt())
    assert [int((p/'scaling_min_freq').read_text()) for p in policies] == [384000, 768000]
    assert all((p/'scaling_governor').read_text() == 'walt\n' for p in policies)
    print('PASS stop while selected: both maxima and WALT restored, minima/governors unchanged')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='fca-') as tmp:
        work = Path(tmp).resolve()
        assert 1 < len(str(work)) < 99
        run(work)
