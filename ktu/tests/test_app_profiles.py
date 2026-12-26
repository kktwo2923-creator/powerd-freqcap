#!/usr/bin/env python3
"""Compare all independent application rows to a reference adapt/ directory."""
from pathlib import Path
import subprocess
import shutil
import sys

API = Path(__file__).resolve().parents[1] / 'app_api'
SHELL = shutil.which('sh') or '/system/bin/sh'
COLS = ('big', 'mid2', 'mid', 'little', 'gpu')

def check(name, ref):
    row = subprocess.check_output([SHELL, '-c', '. "$1"; ktu_app_rows "$2"',
                                   'test', str(API/'app-caps.sh'), name], text=True).split()
    assert len(row) == 3
    for cat, values in zip(('video', 'social', 'reading'), row):
        numbers = values.split(',')
        assert len(numbers) == 5
        for col, value in zip(COLS, numbers):
            assert 1 <= int(value) <= 100
            key = f'cat_{cat}_{col}'
            if col not in ('mid', 'mid2') or key in ref:
                assert ref[key] == value, (name, key, value, ref.get(key))

if __name__ == '__main__':
    if len(sys.argv) == 1:
        check('sm8850', {'cat_video_big':'41', 'cat_video_little':'53', 'cat_video_gpu':'32',
                         'cat_social_big':'46', 'cat_social_little':'56', 'cat_social_gpu':'35',
                         'cat_reading_big':'38', 'cat_reading_little':'47', 'cat_reading_gpu':'31'})
        print('PASS: SM8850 application rows')
    else:
        tables = [p for p in Path(sys.argv[1]).glob('*.conf') if p.stem != '_TEMPLATE']
        assert len(tables) == 29
        for f in tables:
            check(f.stem, dict(line.split('=', 1) for line in f.read_text().splitlines() if line.startswith('cat_')))
        print('PASS: 29 tables x 3 independent application rows, all supplied CPU/GPU columns')
