#!/usr/bin/env python3
"""Build the slim FreqCap module; never execute contents from the base ZIP."""
import argparse
import hashlib
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parent
BASE_HASH = '475379eb99e383f3f8d98b8e15ea7b623b3f3266ef6247f69965dbbf101a9ef6'
NATIVE_BASE_HASH = '3f50a9027b5a88e4d3253ffd5707e86911a5348a8350d2049f81f69e54602fdd'
SMART_BASE_HASH = 'a9e8542a49d60ed22a66866bc3eb6d69bf432d3a27ca6ef0864bc8a9087f0cd0'
# Signing certificate of the original FreqCap APK in the pinned base ZIP.
APP_CERT = '0a6a6575d8631f5eca1ad7519636a2f9a222b85e215eacec5092c00dc5806850'

# Include only runtime dependencies from the pinned ZIP.
NATIVE_API = 'app/api.sh'
BASE_PAYLOAD = (
    'module.prop', 'customize.sh', 'service.sh', 'powerd.sh', 'uninstall.sh',
    'powerd.conf', 'games.txt', 'bin/apkicon', 'bin/applabel.dex',
)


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


def build_native_api():
    source = ROOT / 'app_api'
    script = (source / 'api.sh').read_text()
    for key, name in (('INVENTORY', 'inventory.sh'), ('STRATEGY', 'app-policy.sh'),
                      ('TELEMETRY', 'telemetry.sh'), ('SOC', 'soc-profile.sh'),
                      ('CAPS', 'app-caps.sh'), ('PROFILE_API', 'profile-api.sh'),
                      ('SAVER', 'saver.sh')):
        script = replace(script, f'# @KTU_{key}@', (source / name).read_text().rstrip())
    return script.encode()


def adapt_installer(text):
    setup = (ROOT / 'installer/profile.sh').read_text('utf-8')
    before = '# keep existing powerd.conf as the live config, ship the new one as .bak'
    after = '# merge user-added game packages from the previous install'
    text = replace(text, before, setup.rstrip() + '\n' + before)
    return replace(text, after, '''if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/powerd.conf" ] &&
    grep -q '^ktu_write_profile()' "$MODPATH/app/api.sh"; then
  if _ktu_result=$(sh "$MODPATH/app/api.sh" soc_migrate); then
    if [ "$_ktu_result" = kept ]; then
      ui_print '  已有独立应用档，保留现有配置'
    else
      ui_print "  KTU 升级：$_ktu_result（保留手调全局项；旧配置存为 powerd.conf.prev）"
      ui_print '  分类倍率以独立档为基准，首次迁移重置为 100%；息屏倍率不变'
    fi
  else
    ui_print '  KTU 升级保留旧配置，未切换新档位'
  fi
fi
''' + after)


def release_props(version, code):
    """Use the reviewed six-line template verbatim. Never inherit an old name."""
    text = (ROOT / 'module/module.prop').read_bytes().decode('utf-8')
    fields = ['id', 'name', 'versionCode', 'version', 'author', 'description']
    lines = text.splitlines()
    if [line.partition('=')[0] for line in lines] != fields or text != '\n'.join(lines) + '\n':
        raise ValueError('模块描述文件格式不符')
    values = [line.partition('=')[2] for line in lines]
    if values[:5] != ['powerd_freqcap', '动态智能限频', str(code), 'v' + version, 'Ktwo'] or not values[5]:
        raise ValueError('请先核对模块名称、作者和版本，再打包')
    return text


def install_payload(files, version, code, dex):
    """Embed the install-time updater in the full App bundle."""
    stub = (ROOT / 'installer/prompt.sh').read_text('utf-8')
    stub = replace(replace(stub, '@FC_VERSION@', version), '@FC_CODE@', code)
    original = files['customize.sh'].decode('utf-8')
    original = replace(original, 'MODID=powerd_freqcap\nOLD_DIR=',
                       'MODID=powerd_freqcap\n' + stub.rstrip() + '\nOLD_DIR=')
    original = replace(original, '已安装 KTU 精简版 v' + version + '（ARM64）',
                       '已安装 动态智能限频 $(sed -n \'s/^version=//p\' "$MODPATH/module.prop")（ARM64）')
    if not dex.startswith(b'dex\n') or b'top/ktwo/installer/InstallOta;' not in dex:
        raise ValueError('unrecognized install-time DEX')
    files['customize.sh'] = original.encode('utf-8')
    files['install.dex'] = dex
    # Format version is a compatibility contract. A breaking layout or
    # migration change must use a different contract and require manual install.
    files['install.sha256'] = ('FC_INSTALL_V1\n' + ''.join(
        hashlib.sha256(data).hexdigest() + '  ' + name + '\n'
        for name, data in sorted(files.items()))).encode('ascii')


def strip_binary(source, output, version, strip):
    # Leave the development ELF (and its symbols) intact.
    subprocess.run([strip, '--strip-all', '-o', output, source], check=True)
    output.chmod(0o755)
    got = subprocess.check_output([output, '--version'], text=True).strip()
    if got != f'ktu-{version}':
        raise ValueError(f'{source.name}: expected ktu-{version}, got {got}')


def put_app(files, apk, aapt2, apksigner):
    gradle = (ROOT.parent / 'freqcap/app/build.gradle.kts').read_text()
    expected_code = re.search(r'^\s*versionCode\s*=\s*(\d+)\s*$', gradle, re.M)[1]
    expected_name = re.search(r'^\s*versionName\s*=\s*"([0-9.]+)"\s*$', gradle, re.M)[1]
    badge = subprocess.check_output([aapt2, 'dump', 'badging', apk], text=True)
    version = re.search(r"^package: name='([^']+)' versionCode='(\d+)' versionName='([^']+)'", badge, re.M)
    if not version or version.groups() != ('com.ktwo.freqcap', expected_code, expected_name):
        raise ValueError(f'请提供已编译的对齐版 FreqCap {expected_name} ({expected_code})')
    certs = subprocess.check_output([apksigner, 'verify', '--print-certs', apk], text=True)
    sha256 = re.findall(r'^Signer #\d+ certificate SHA-256 digest: ([0-9a-f]{64})$', certs, re.M)
    if sha256 != [APP_CERT]:
        raise ValueError('APK 签名与底包不一致，不可用于覆盖升级')
    files['app/freqcap.apk'] = apk.read_bytes()
    files['app/version'] = (expected_code + '\n').encode()
    files['app/version_name'] = (expected_name + '\n').encode()


def build(args):
    version_h = (ROOT / 'src/version.h').read_text()
    version = re.search(r'^#define KTU_VERSION "([^"\n]+)"$', version_h, re.M)[1]
    code = re.search(r'^#define KTU_VERSION_CODE (\d+)$', version_h, re.M)[1]
    digest = hashlib.sha256(args.base.read_bytes()).hexdigest()
    if digest not in (BASE_HASH, NATIVE_BASE_HASH, SMART_BASE_HASH):
        raise ValueError('底包 SHA-256 与原始 ZIP、原生版 1408 / 1411 均不一致')
    outputs = [args.output] + ([args.fps_out] if args.fps_out else [])
    if len({p.resolve() for p in outputs}) != len(outputs):
        raise ValueError('模块和诊断工具必须使用不同输出路径')
    for p in outputs:
        if p.exists():
            raise FileExistsError(p)

    with zipfile.ZipFile(args.base) as z:
        # Read only explicitly selected entries from the pinned ZIP.
        files = {name: z.read(name) for name in BASE_PAYLOAD}
    orig = files.copy()
    extras = None
    with tempfile.TemporaryDirectory(prefix='ktu-release-') as tmp:
        powerd = Path(tmp) / 'powerd'
        strip_binary(ROOT / 'powerd', powerd, version, args.strip)
        files['bin/powerd'] = powerd.read_bytes()
        if args.fps_out:
            ktufps = Path(tmp) / 'ktufps'
            strip_binary(ROOT / 'ktufps', ktufps, version, args.strip)
            extras = ktufps.read_bytes()

    def update(name, func):
        files[name] = func(files[name].decode()).encode()

    migration = (ROOT / 'migrations/retire_sleep.sh').read_text()
    recover_start = migration.index('# Restart-only recovery')
    staging = migration[:recover_start]
    recovery = (migration[:migration.index('_ktu_sleep_boot_id()')] +
                migration[migration.index('_ktu_sleep_safe_snapshot()'):migration.index('# Save the legacy boot ID')] +
                migration[recover_start:])

    def props(s):
        if not re.search(r'^id=powerd_freqcap$', s, re.M):
            raise ValueError('底包 ID 不匹配')
        return release_props(version, code)

    def conf(s):
        legacy_mode = re.search(r'^LIMIT_MODE=(\w+)\b', s, re.M)
        # Don't reset the supplied base's defaults or enable unsupported features.
        if legacy_mode is None:
            s = set_key(s, 'LIMIT_MODE', 'advanced')
        for k, v in [('WALT_CAP_ENABLED', '1')]:
            if not re.search(rf'^{k}=', s, re.M):
                s = set_key(s, k, v)
        # A fresh install uses a conservative percentage and explicit opt-in.
        # customize.sh preserves the existing file on upgrades, including its GPU_PCT.
        s = set_key(s, 'GPU_PCT', '70')
        s = re.sub(r'^SCENE_INTERACTIVE_PCT=[^\n]*\n?', '', s, flags=re.M)
        s = set_key(s, 'SMART_EM', 'off')
        s = set_key(s, 'SMART_PASSIVE', '0')
        return set_key(s, 'GPU_CAP_ENABLED', '0')

    def customize(s):
        removed = ('post-fs-data.sh', 'backup-before-install.sh', 'rollback.sh', 'bin/fas-rs')
        for name in removed:
            s, n = re.subn(rf'^set_perm "\$MODPATH/{re.escape(name)}"[^\n]*\n', '', s, flags=re.M)
            if n != 1:
                raise ValueError(f'expected exactly one permission entry for {name}')
        s = replace(s, '# 升级自 v1.2.6 早期包时清理旧命名的二进制品\nrm -f "$MODPATH/bin/powerd-core" 2>/dev/null\n', '')
        s = edit(s, '# ── 深度睡眠：', '# 内置 APP：刷入时直接安装', staging + '\n'
                 'ktu_stage_sleep_recovery "$OLD_DIR" "$MODPATH" || ui_print "  旧 Doze 账本未能迁移"\n'
                 'if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/app_policies.tsv" ] && [ ! -L "$OLD_DIR/app_policies.tsv" ]; then\n'
                 '  cp -f "$OLD_DIR/app_policies.tsv" "$MODPATH/app_policies.tsv" || abort "无法迁移应用策略"\n'
                 '  set_perm "$MODPATH/app_policies.tsv" 0 0 0644\n'
                 'fi\n\n')
        s = replace(s, '$MODPATH/webroot/api.sh', '$MODPATH/app/api.sh')
        return replace(s, 'ui_print "  已安装 powerd v1.2.6（ARM64）"',
                       f'ui_print "  已安装 KTU 精简版 v{version}（ARM64）"')

    def service(s):
        start = '# 模块被禁用时不启动守护进程。'
        end = '# 内置 APP 兜底安装'
        s = replace(s, '$MODDIR/webroot/api.sh', '$MODDIR/app/api.sh')
        return edit(s, start, end, recovery + '\n'
                    'ktu_retire_sleep "$MODDIR" "$BOOT_ID" || printf "%s\\n" "[KTU] 旧 Doze 白名单尚未全部归还" >> "$MODDIR/powerd.log"\n'
                    '# 模块被禁用时不启动守护进程。\n[ -f "$MODDIR/disable" ] && exit 0\n\n')

    def uninstall(s):
        return s[:s.index('# 深度睡眠守护：')] + '''if ! sh "$MODDIR/powerd.sh" stop >/dev/null 2>&1; then
  exit 1  # Keep recovery state if the core could not confirm restoration.
fi
rm -f "$MODDIR/pause" "$MODDIR/state" "$MODDIR/run/status" 2>/dev/null
exit 0
'''

    update('module.prop', props)
    update('powerd.conf', conf)
    if digest == BASE_HASH:
        update('customize.sh', customize)
        update('service.sh', service)
        update('uninstall.sh', uninstall)
    else:
        update('customize.sh', lambda s: re.sub(r'(已安装 KTU 精简版 v)[0-9.]+', rf'\g<1>{version}', s))
    def keep_smart_model(s):
        marker = '# 内置 APP：刷入时直接安装'
        pos = s.index(marker)
        return s[:pos] + (
            'if [ -n "$OLD_DIR" ] && [ ! -L "$OLD_DIR/run" ] && _ktu_sleep_safe_snapshot "$OLD_DIR/run/smart-model"; then\n'
            '  mkdir -p "$MODPATH/run" || abort "无法创建模块状态目录"\n'
            '  cp -f "$OLD_DIR/run/smart-model" "$MODPATH/run/smart-model" || abort "无法迁移智能学习记录"\n'
            '  set_perm "$MODPATH/run/smart-model" 0 0 0644\n'
            'fi\n\n'
        ) + s[pos:]
    if digest != SMART_BASE_HASH:  # 1411 already migrates the model.
        update('customize.sh', keep_smart_model)
    if files['customize.sh'].count(b'cp -f "$OLD_DIR/run/smart-model"') != 1:
        raise ValueError('智能模型迁移入口数不符')
    update('customize.sh', adapt_installer)
    files[NATIVE_API] = build_native_api()
    files['ABS-LICENSE'] = (ROOT / 'ABS-LICENSE').read_bytes()
    files['NOTICE.smart.md'] = (ROOT / 'NOTICE.smart.md').read_bytes()
    app_note = f'含原签名 App {version}（{code}）。' if args.app_apk else '不内置 APK。'
    files['updatelog.txt'] = (f'动态智能限频 v{version} / {code}。{app_note}\n'
                              '常态省电：兼容的 ColorOS 状态栏下，电池随信号图标切换深浅色，充电优先绿色；内置百分比可能短暂闪动。\n'
                              '保留原息屏时间及高刷设置，游戏时自动暂停，退出只恢复本功能关闭的省电。KTU 和 Kin 共用一个开关。\n'
                              '性能预览：按芯片匹配全局均衡档，命中分类时改用独立 CPU/GPU 档位；GPU 仍须手动开启。\n'
                              '分类倍率只调整本类 CPU 上限，100% 为该分类原档。息屏沿用全局倍率；游戏和黑名单交还系统。\n'
                              '精简常驻内存，前台提示及配置变更快速响应。首次迁移保留手调全局值，六类应用倍率重置为100%，旧配置另存。\n'
                              '有新版才提示：音量上键下载新版，音量下键安装当前包。\n'
                              '15 秒没有选择、离线或新版校验失败时继续安装本地包。\n'
                              '保留原有配置迁移、游戏豁免和 CPU 节点冲突保护。\n').encode()
    if args.app_apk:
        put_app(files, args.app_apk, args.aapt2, args.apksigner)
        if (files['app/version'].decode().strip(), files['app/version_name'].decode().strip()) != (code, version):
            raise ValueError('模块与 App 的版本和版本码必须一致')
        if not args.install_dex:
            raise ValueError('完整模块需要 --install-dex（先构建 installer/InstallOta.java）')
    else:
        update('customize.sh', lambda text: replace(edit(text, '# 内置 APP：刷入时直接安装', 'ui_print "  已安装 KTU', ''), '已安装 KTU 精简版', '已安装 动态智能限频'))
        update('service.sh', lambda text: edit(text, '# 内置 APP 兜底安装', 'exec "$MODDIR/bin/powerd"', ''))
    # Inline into app/api.sh: retain FC_INSTALL_V1 and the existing OTA allow-list.
    update('service.sh', lambda s: replace(s, 'exec "$MODDIR/bin/powerd" --daemon',
        'sh "$MODDIR/app/api.sh" saver boot >/dev/null 2>&1 || :\n'
        'exec "$MODDIR/bin/powerd" --daemon'))
    update('uninstall.sh', lambda s: replace(s, 'if ! sh "$MODDIR/powerd.sh" stop',
        'sh "$MODDIR/app/api.sh" saver cleanup >/dev/null 2>&1 || :\n'
        'if ! sh "$MODDIR/powerd.sh" stop'))
    # Finalize the hash manifest only after all service/uninstall changes.
    if args.app_apk:
        install_payload(files, version, code, args.install_dex.read_bytes())
    preserved = ('powerd.sh', 'games.txt', 'bin/apkicon', 'bin/applabel.dex')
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
            executable = n.endswith('.sh') or n in ('bin/apkicon', 'bin/powerd')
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
    if args.fps_out:
        args.fps_out.parent.mkdir(parents=True, exist_ok=True)
        with args.fps_out.open('xb') as f:
            f.write(extras)
        args.fps_out.chmod(0o755)
        print(f'{args.fps_out} {len(extras)} bytes (optional)')
        print(f'SHA-256 {hashlib.sha256(extras).hexdigest()}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('base', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--strip', default='strip', help='ELF strip tool (default: strip)')
    parser.add_argument('--fps-out', type=Path, help='write ktufps separately, not into the module')
    app = parser.add_mutually_exclusive_group(required=True)
    app.add_argument('--app-apk', type=Path, help='bundle the aligned, original-certificate App APK')
    app.add_argument('--no-app-apk', action='store_true', help='build an unbundled test module with the native interface only')
    parser.add_argument('--aapt2', default='aapt2')
    parser.add_argument('--install-dex', type=Path, help='D8-compiled installer class (full bundle only)')
    parser.add_argument('--apksigner', default='apksigner')
    try:
        build(parser.parse_args())
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        sys.exit(f'package: {exc}')
