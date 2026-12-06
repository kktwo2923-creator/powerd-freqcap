#!/usr/bin/env python3
"""Verify retired Doze has no startup payload and only old temporary entries are cleaned."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def check(root, archive=None):
    module = root / 'module with space'
    old = root / 'old module'
    for path in (module, old):
        (path / 'run').mkdir(parents=True)
    script = ROOT / 'migrations/retire_sleep.sh'
    staged = module / 'run/legacy-sleep-recovery'
    original = old / 'run/ds_snap.conf'
    sink = root / 'invocations'
    bin_dir = root / 'bin'
    bin_dir.mkdir()

    def tool(name, data):
        p = bin_dir / name
        p.write_text('#!/bin/sh\n' + data)
        p.chmod(0o755)

    tool('getprop', 'printf "1\\n"\n')
    tool('cmd', 'printf "%s\\n" "$*" >> "$KTU_FIX_LOG"\n'
                '[ "$1:$2" = deviceidle:whitelist ] || exit 4\n'
                '[ "$3" != "$KTU_FIX_FAIL" ]\n')
    env = dict(os.environ, PATH=f'{bin_dir}:{os.environ["PATH"]}', KTU_FIX_LOG=str(sink), KTU_FIX_FAIL='-org.old.retry')

    def shell(body, *args, check=True):
        return sp.run(['sh', '-c', '. "$1"; shift; '+body, 'fixture', script, *args],
                      env=env, check=check, text=True, capture_output=True, timeout=10)

    assert not shell('ktu_retire_sleep "$1" next-boot', module).stderr
    assert not sink.exists()
    allowed = 'added=org.old.good\nadded=org.old.retry\n'
    payload = allowed + ('added=org.old.good\nadded=org..bad\nadded=-a\nadded=org.9bad\n'
                         'added=org.old.bad:remote\nwhite=org.user.owned\ndozed=1\n')
    original.write_text(payload)
    (old / 'run/powerd.boot_id').write_text('old-boot\n')
    shell('ktu_stage_sleep_recovery "$1" "$2"', old, module)
    assert original.read_text() == payload
    assert not sink.exists()
    header = staged.read_text().splitlines()[:2]
    assert header[0] == 'old_boot=old-boot'
    same_boot = header[1].removeprefix('staged_boot=')
    assert same_boot and same_boot != 'next-boot'
    shell('ktu_retire_sleep "$1" "$2"', module, same_boot)
    assert not sink.exists() and staged.exists()
    assert shell('ktu_retire_sleep "$1" next-boot', module, check=False).returncode == 1
    assert sink.read_text().splitlines() == ['deviceidle whitelist -org.old.good', 'deviceidle whitelist -org.old.retry']
    assert staged.read_text().endswith('added=org.old.retry\n')
    assert 'dozed=' not in staged.read_text() and 'org.old.good' not in staged.read_text()
    env['KTU_FIX_FAIL'] = ''
    shell('ktu_retire_sleep "$1" next-boot', module)
    assert sink.read_text().splitlines()[-1] == 'deviceidle whitelist -org.old.retry'
    assert not staged.exists()
    count = len(sink.read_text().splitlines())
    shell('ktu_retire_sleep "$1" next-boot', module)
    assert len(sink.read_text().splitlines()) == count

    if archive:
        with zipfile.ZipFile(archive) as z:
            assert not {'deep_sleep.sh','dsleep.conf','ds_white.txt','ds_labels.txt'}.intersection(z.namelist())
            assert not any(n.startswith('webroot/') or n.endswith(('.html','.js','.css')) for n in z.namelist())
            service = z.read('service.sh').decode()
            install = z.read('customize.sh').decode()
            api = z.read('app/api.sh').decode()
            assert 'ktu_stage_sleep_recovery "$OLD_DIR" "$MODPATH"' in install
            assert 'ktu_retire_sleep "$MODDIR" "$BOOT_ID"' in service
            assert 'deviceidle force-idle' not in service and 'deviceidle unforce' not in service
            assert 'cmd deviceidle' not in install and 'cmd_ds_' not in api
            assert 'app_policies_get)' in api and 'app_policy_set)' in api
    print('PASS retired Doze: no active payload, no same-boot mutation, only recorded temporary packages, failed entries retried')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='ktu-retire-sleep-') as temp:
        check(Path(temp), Path(sys.argv[1]) if len(sys.argv) > 1 else None)
