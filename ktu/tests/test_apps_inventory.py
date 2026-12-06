#!/usr/bin/env python3
"""Exercise the shipped apps_all endpoint against an isolated temporary module."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
from zipfile import ZipFile


MOCK_AM = '''#!/bin/sh
[ "$1" = get-current-user ] || exit 2
printf '0\\n'
'''
MOCK_PM = '''#!/bin/sh
[ "$1 $2" = 'list users' ] && { printf 'Users:\\n  UserInfo{0:Owner:13} running\\n  UserInfo{999:Clone:30} running\\n'; exit 0; }
[ "$1 $2" = 'list packages' ] || exit 2
[ ! -e "$CATALOG_FIXTURE/fail" ] || exit 3
case "$*" in
  *'--user 999'*) printf 'package:org.clone.only\\npackage:com.example.shared\\n' ;;
  *'--user 0'*|'list packages')
    printf 'package:android\\npackage:com.example.shared\\npackage:com.example.old\\n'
    if [ -f "$CATALOG_FIXTURE/new" ]; then printf 'package:com.example.new\\n'; fi
    n=1
    while [ "$n" -le 570 ]; do printf 'package:com.fixture.app%s\\n' "$n"; n=$((n+1)); done ;;
esac
'''
MOCK_TIMEOUT = '''#!/bin/sh
shift
case "$1" in /system/bin/app_process|app_process) printf 'com.example.shared\\t已知标签\\n'; exit 124;; esac
exec "$@"
'''


def run(archive):
    if os.geteuid() != 0:
        # Test packages use a sandbox root (or a fake id shim just for this module).
        mock_id = True
    else:
        mock_id = False
    with tempfile.TemporaryDirectory(prefix='ktu-app-catalog-test-') as folder:
        root = Path(folder)
        for sub in ('commands', 'run', 'app', 'bin'):
            (root / sub).mkdir()
        with ZipFile(archive) as z:
            (root / 'app/api.sh').write_bytes(z.read('app/api.sh'))
            (root / 'bin/applabel.dex').write_bytes(z.read('bin/applabel.dex'))
        scripts = {'am': MOCK_AM, 'pm': MOCK_PM, 'cmd': '#!/bin/sh\nexit 127\n',
                   'timeout': MOCK_TIMEOUT, 'dumpsys': '#!/bin/sh\nexit 2\n'}
        if mock_id:
            scripts['id'] = '#!/bin/sh\necho 0\n'
        for name, text in scripts.items():
            p = root / 'commands' / name
            p.write_text(text)
            p.chmod(0o755)
        cache = root / 'run/apps.cache'
        cache.write_text('com.example.shared\t缓存名称\ncom.example.removed\t旧应用\n')
        env = dict(os.environ, PATH=f'{root / "commands"}:{os.environ["PATH"]}', CATALOG_FIXTURE=str(root))

        def api(*args):
            return sp.run(['sh', root / 'app/api.sh', *args], text=True, capture_output=True,
                          env=env, timeout=12)

        def inventory(*args):
            result = api('apps_all', *args)
            assert result.returncode == 0, result.stderr or result.stdout
            data = dict(line.split('\t', 1) for line in result.stdout.splitlines())
            assert len(data) == len(result.stdout.splitlines()), 'duplicate packages'
            return data

        first = inventory()
        assert 'org.clone.only' in first, f'accessibly installed clone missing: returned only {len(first)} apps'
        assert 'android' in first and 'com.fixture.app570' in first and len(first) == 574
        assert 'com.example.removed' not in first, 'removed package cannot keep appearing from cache'
        assert first['com.example.shared'] == '缓存名称', 'keep last usable label independently of membership'
        assert 'com.example.new' not in first
        (root / 'new').touch()
        refreshed = inventory('force')
        assert 'com.example.new' in refreshed and len(refreshed) == 575
        (root / 'fail').touch()
        failed = api('apps_all', 'force')
        assert failed.returncode != 0 and failed.stdout.startswith('ERR:'), 'failure must not look like a successful empty/stale refresh'
        print('PASS: live inventory, 575 apps without truncation, clone profile, deduplication, stale removal, force refresh and real error')


if __name__ == '__main__':
    run(Path(sys.argv[1]).resolve())
