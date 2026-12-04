#!/usr/bin/env python3
"""Build the FreqCap shell with the KTU core; never execute archive contents."""
import argparse
import hashlib
from pathlib import Path
import re
import stat
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parent
BASE_HASH = '475379eb99e383f3f8d98b8e15ea7b623b3f3266ef6247f69965dbbf101a9ef6'


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f'expected one matching upstream anchor: {old[:75]}')
    return text.replace(old, new, 1)


def set_key(text, key, value):
    pattern = rf'^{re.escape(key)}=.*$'
    if re.search(pattern, text, re.M):
        return re.sub(pattern, lambda _: f'{key}={value}', text, flags=re.M)
    return text.rstrip('\n') + f'\n{key}={value}\n'


def edit(text, begin, end, new):
    lo = text.index(begin)
    hi = text.index(end, lo + len(begin))
    return text[:lo] + new + text[hi:]


def adapt_api(text):
    text = replace(text, 'LOG_FILE="$MODDIR/powerd.log"\n', '''LOG_FILE="$MODDIR/powerd.log"

# Probe validates PID, start time and module binary without relying on pidof.
_core_pid() { "$MODDIR/bin/powerd" --probe 2>/dev/null; }
_json_escape() { printf '%s' "$1" | sed 's/\\\\/\\\\\\\\/g; s/"/\\\\"/g' | tr '\\n\\r\\t' '   '; }
''')
    text = edit(text, '  _st=""; read -r _st', '  _paused=0;', '''  _st=stopped
  _pid=$(_core_pid) && { _alive=1; _st=running; } || { _pid=; _alive=0; }
''')
    text = replace(text, '  _game=""; _gpu=""; _last=""; _screen=""; _scene=""; _soc=""\n  if [ -f "$RUN_DIR/status" ]; then',
                   '  _game=""; _gpu=""; _last=""; _screen=""; _scene=""; _soc=""; _fg=""; _mode=""\n  if [ "$_alive" = 1 ] && [ -f "$RUN_DIR/status" ]; then')
    text = replace(text, '        game_pkg) _game="$_v" ;;', '''        state) case "$_v" in running|game) _st="$_v" ;; esac ;;
        fg) _fg="$_v" ;;
        limit_mode) _mode="$_v" ;;
        game_pkg) _game="$_v" ;;''')
    lo = text.index("  printf '{\"state\":")
    hi = text.index('\n  exit 0', lo)
    text = text[:lo] + '''  if [ "$_alive" = 0 ]; then _mode=off; fi
  case "$_mode" in basic|advanced|off) ;; *) _mode=advanced ;; esac
  # Only machine strings can be supplied by arbitrary vendor properties here.
  _soc=$(_json_escape "$_soc")
  printf '{"state":"%s","alive":%d,"paused":%d,"pid":"%s","game_pkg":"%s","gpu_result":"%s","last_seen":"%s","screen":"%s","scene":"%s","soc":"%s","fg":"%s","limit_mode":"%s","engine":"bin"}\\n' \\
    "$_st" "$_alive" "$_paused" "$_pid" "$_game" "$_gpu" "$_last" "$_screen" "$_scene" "$_soc" "$_fg" "$_mode"''' + text[hi:]
    text = edit(text, 'cmd_status() {', 'cmd_log() {', '')
    text = replace(text, '  status) cmd_status ;;\n', '')
    text = replace(text, 'CONF_KEYS="GOV_TUNE_ENABLED', 'CONF_KEYS="WALT_CAP_ENABLED SCENE_INTERACTIVE_PCT GOV_TUNE_ENABLED')
    text = replace(text, '      LIMIT_MODE) v=advanced ;;', '      LIMIT_MODE) v=advanced ;;\n      WALT_CAP_ENABLED) v=1 ;;\n      SCENE_INTERACTIVE_PCT) v=75 ;;')
    text = replace(text, '    LIMIT_MODE) case "$v" in basic|advanced|off) ;; *) err "模式非法（basic|advanced|off）" ;; esac ;;',
                   '    LIMIT_MODE) case "$v" in basic|advanced|off) ;; *) err "模式非法（basic|advanced|off）" ;; esac ;;\n    WALT_CAP_ENABLED) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;\n    SCENE_INTERACTIVE_PCT) num=1; min=5; max=100 ;;')
    text = edit(text, '  # 打开内核参数总开关', '  echo OK\n}\n\ncmd_games_list()', '')
    text = edit(text, 'cmd_restart() {', 'cmd_governors() {', '''# Reuse the core lifecycle; never signal a PID from a stale record in this script.
_queue_core() {
  if command -v setsid >/dev/null 2>&1; then
    setsid "$MODDIR/bin/powerd" "$1" --config "$CONF" </dev/null >/dev/null 2>&1 &
  else
    nohup "$MODDIR/bin/powerd" "$1" --config "$CONF" </dev/null >/dev/null 2>&1 &
  fi
}

cmd_restart() {
  local before pid i=0
  case "$(_mode_read)" in
    off) "$MODDIR/bin/powerd" --stop --config "$CONF" >/dev/null || err "关闭限频后未能确认恢复"; echo OK; return ;;
  esac
  before=$(_core_pid) || before=
  rm -f "$MODDIR/pause"
  _queue_core --restart
  while [ "$i" -lt 22 ]; do
    sleep 1; i=$((i + 1))
    pid=$(_core_pid) || continue
    if [ "$pid" != "$before" ]; then echo "OK pid=$pid"; return 0; fi
  done
  err "重启未确认，请查看 powerd.log"
}

''')
    text = edit(text, '_gov_apply_all() {', 'cmd_gov_tunables() {', '')
    text = edit(text, 'cmd_gov_set() {', 'cmd_about() {',
                'cmd_gov_set() { err "KTU 核心不修改调速器参数"; }\n\n')
    text = edit(text, '_daemon_alive() {', '# 切换中标记',
                '_daemon_alive() { _core_pid >/dev/null; }\n_daemon_pid() { _core_pid || :; }\n\n')
    text = replace(text, '  gov=$(_conf_read GOV_TUNE_ENABLED)', '  gov=0 # KTU 不调速器参数；旧设置保留但不生效\n  aux=0 # 不运行旧 AUX/FAS 决策')
    text = replace(text, '''      setsid /system/bin/sh -c "POWERD_MKSH=1 /system/bin/sh '$MODDIR/powerd.sh' stop >/dev/null 2>&1" </dev/null >/dev/null 2>&1 &''', '      _queue_core --stop')
    text = replace(text, '''  setsid /system/bin/sh -c "POWERD_MKSH=1 /system/bin/sh '$MODDIR/powerd.sh' restart >/dev/null 2>&1" </dev/null >/dev/null 2>&1 &
  echo OK
}

# 异步应用''', '''  _queue_core --restart
  echo OK
}

# 异步应用''')
    text = edit(text, 'cmd_apply_async() {', 'require_root\n_log_api', '''cmd_apply_async() {
  _switch_mark
  case "$(_mode_read)" in off) _queue_core --stop ;; *) _queue_core --restart ;; esac
  echo OK
}

''')
    text = edit(text, 'cmd_fengchi_set() {', '# ---- 场景包名管理 ----', '''cmd_fengchi_set() { err "KTU 核心不修改风驰参数或节点权限"; }
cmd_fengchi_available() { printf '{"available":0,"governors":""}\\n'; }

''')
    return text

def build(args):
    version_h = (ROOT / 'src/version.h').read_text()
    version = re.search(r'^#define KTU_VERSION "([^"\n]+)"$', version_h, re.M)[1]
    code = re.search(r'^#define KTU_VERSION_CODE (\d+)$', version_h, re.M)[1]
    if hashlib.sha256(args.base.read_bytes()).hexdigest() != BASE_HASH:
        raise ValueError('底包 SHA-256 与用户提供的原始 ZIP 不一致')
    if args.output.exists():
        raise FileExistsError(args.output)

    with zipfile.ZipFile(args.base) as z:
        # The pinned ZIP is read in memory, so no expansion of its filesystem paths.
        files = {i.filename: z.read(i) for i in z.infolist() if not i.is_dir()}
    orig = files.copy()
    for name in ('powerd', 'ktufps'):
        binary = ROOT / name
        got = subprocess.check_output([binary, '--version'], text=True).strip()
        if got != f'ktu-{version}':
            raise ValueError(f'{name}: expected ktu-{version}, got {got}')
        files[f'bin/{name}'] = binary.read_bytes()

    def update(name, func):
        files[name] = func(files[name].decode()).encode()

    def props(s):
        s = set_key(s, 'version', f'v{version}')
        s = set_key(s, 'versionCode', code)
        s = set_key(s, 'description', 'KTU 核心：FreqCap 前台识别，按场景限制 CPU 上限，可选同步 WALT cap；系统改写后让步，不改最低频、调速器或频率节点权限。保留原 App 和 WebUI。')
        # This offline ZIP is not published to the original OTA channel.
        return re.sub(r'^updateJson=.*\n?', '', s, flags=re.M)

    def conf(s):
        legacy_mode = re.search(r'^LIMIT_MODE=(\w+)\b', s, re.M)
        # Don't reset the supplied base's defaults or enable unsupported features.
        if legacy_mode is None:
            s = set_key(s, 'LIMIT_MODE', 'advanced')
        for k, v in [('WALT_CAP_ENABLED', '1'), ('SCENE_INTERACTIVE_PCT', '75')]:
            if not re.search(rf'^{k}=', s, re.M):
                s = set_key(s, k, v)
        return s

    def customize(s):
        s = replace(s, 'set_perm "$MODPATH/bin/fas-rs"', 'set_perm "$MODPATH/bin/ktufps"                0 0 0755\nset_perm "$MODPATH/bin/fas-rs"')
        s = replace(s, 'ui_print "  已安装 powerd v1.2.6（ARM64）"',
                    f'ui_print "  已安装 KTU 核心 v{version}（ARM64）"')
        return s

    def uninstall(s):
        start = 'sh "$MODDIR/powerd.sh" stop >/dev/null 2>&1\n'
        pos = s.index(start)
        return s[:pos] + '''if ! sh "$MODDIR/powerd.sh" stop >/dev/null 2>&1; then
  exit 1  # Keep recovery state if the core could not confirm restoration.
fi
rm -f "$MODDIR/pause" "$MODDIR/state" "$MODDIR/run/status" 2>/dev/null
exit 0
'''

    update('module.prop', props)
    update('powerd.conf', conf)
    update('customize.sh', customize)
    update('webroot/api.sh', adapt_api)
    update('uninstall.sh', uninstall)
    files.pop('update.json')  # stale download URL for 1.2.7; don't advertise 1.4.1 there
    files['updatelog.txt'] = (f'v{version}：替换为 KTU 限频核心，保留原 App/WebUI；只控制 CPU 最大频率及可选 WALT cap。\n'
                              '兼容基础、进阶、关闭和启停/重启接口；附带独立帧提交探针。\n').encode()
    files['README.md'] = f'''# 自适配动态限频 v{version}（KTU 核心）

基于提供的 `自适配动态限频v1.4.0.zip`（包内旧版本为 1.3.0）重新打包，沿用模块 ID `powerd_freqcap`。保留原 App 1.0.2、WebUI 前端、游戏名单、深睡脚本；未更改或发布 OTA。

- **限频**：只控制 `scaling_max_freq` 和可选 WALT 原生簇上限（`WALT_CAP_ENABLED=1`）。不改最低频、governor 或频率节点权限。同场景检测到系统改写后让步；游戏、黑名单或停止时只释放 KTU 仍持有的上限。
- **模式**：`basic` 不叠加日用场景倍率，仍保留游戏和黑名单让步；`advanced` 可用应用场景倍率；`off` 恢复并停止写入。
- **前台**：优先 FreqCap 无障碍的 `topapp.txt`（须有发布器，原 App 并不自带），无新鲜推送时使用唯一合法的 `top-app` cpuset 候选。不读取 Kin。`run/app_fg` 和 `run/status` 供原界面读取。
- **旧功能边界**：原设置页可能显示旧控件，KTU 不接管 GPU、AUX、FAS 调度和调速器参数；旧 FAS 文件未被启动。深睡为原模块的独立组件。
- **诊断**：`bin/ktufps <PID> 5 --auto` 只统计缓冲区提交，不自动运行、不参与限频。
'''.encode()

    preserved = ('app/freqcap.apk', 'app/version', 'app/version_name', 'service.sh',
                 'games.txt', 'deep_sleep.sh', 'bin/apkicon', 'bin/applabel.dex', 'bin/fas-rs',
                 *(n for n in orig if n.startswith('webroot/') and n != 'webroot/api.sh'))
    if any(files[n] != orig[n] for n in preserved):
        raise ValueError('原包非核心资源发生意外更改')
    for n, data in files.items():
        if n.endswith('.sh'):
            subprocess.run(['sh', '-n'], input=data, check=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.output, 'x', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for n, data in sorted(files.items()):
            meta = zipfile.ZipInfo(n, date_time=(2026, 1, 1, 0, 0, 0))
            meta.create_system = 3
            executable = n.endswith('.sh') or n in ('bin/apkicon', 'bin/fas-rs', 'bin/powerd', 'bin/ktufps')
            meta.external_attr = (stat.S_IFREG | (0o755 if executable else 0o644)) << 16
            z.writestr(meta, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
    with zipfile.ZipFile(args.output) as z:
        if z.testzip() is not None or len(z.infolist()) != len(files):
            raise ValueError('打包后 ZIP 校验失败')
        for n, expected in files.items():
            if z.read(n) != expected:
                raise ValueError(f'打包后内容不符：{n}')
    print(f'{args.output} v{version}/{code} {len(files)} files {args.output.stat().st_size} bytes')
    print(f'SHA-256 {hashlib.sha256(args.output.read_bytes()).hexdigest()}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('base', type=Path)
    parser.add_argument('output', type=Path)
    try:
        build(parser.parse_args())
    except (OSError, ValueError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        sys.exit(f'package: {exc}')
