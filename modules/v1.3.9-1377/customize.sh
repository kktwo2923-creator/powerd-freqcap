#!/system/bin/sh
# Install-time customization: keep user config, merge game list, set permissions.
MODID=powerd_freqcap
OLD_DIR=""
for _c in "/data/adb/modules/$MODID" "/data/adb/modules_update/$MODID" "/data/adb/ap/modules/$MODID" "/data/adb/ksu/modules/$MODID"; do
  if [ -d "$_c" ] && [ "$_c" != "$MODPATH" ]; then OLD_DIR="$_c"; break; fi
done
# 与 Kin 互斥：安装前检测，绝不改动对方模块
_kin_mod_active() {
  _d="$1"
  [ -d "$_d" ] || return 1
  [ -f "$_d/disable" ] && return 1
  [ -f "$_d/remove" ] && return 1
  return 0
}
if _kin_mod_active "${POWERD_KIN_MODULE_DIR:-/data/adb/modules/Kin}" ||    _kin_mod_active "${POWERD_KIN_MODULE_UPDATE_DIR:-/data/adb/modules_update/Kin}"; then
  abort "检测到已启用的 Kin 调度模块，为避免频率争写已中止安装。请先禁用或卸载 Kin。"
fi

# keep existing powerd.conf as the live config, ship the new one as .bak
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/powerd.conf" ]; then
  cp -f "$MODPATH/powerd.conf" "$MODPATH/powerd.conf.bak" 2>/dev/null
  cp -f "$OLD_DIR/powerd.conf" "$MODPATH/powerd.conf" 2>/dev/null
  ui_print "  保留现有 powerd.conf（包内默认配置存为 powerd.conf.bak）"

  # ── v1.2.8 迁移：默认限频模式改为「基础」 ─────────────────────────────
  # 只对「从 1294 之前升级上来」的用户迁移一次：老版本默认是进阶（功能全但开销高），
  # 1.2.8 起官方默认是基础。已经是 1294+ 的用户不再干预，避免把用户手选的进阶
  # 在每次升级时反复重置。
  _old_code=0
  if [ -f "$OLD_DIR/module.prop" ]; then
    _oc=$(sed -n 's/^versionCode=//p' "$OLD_DIR/module.prop" 2>/dev/null | tr -d ' \r' | head -1)
    case "$_oc" in ''|*[!0-9]*) ;; *) _old_code=$_oc ;; esac
  fi
  if [ "$_old_code" -lt 1294 ]; then
    if grep -q '^LIMIT_MODE=' "$MODPATH/powerd.conf" 2>/dev/null; then
      sed -i 's/^LIMIT_MODE=.*/LIMIT_MODE=basic/' "$MODPATH/powerd.conf" 2>/dev/null
    else
      printf 'LIMIT_MODE=basic\n' >> "$MODPATH/powerd.conf" 2>/dev/null
    fi
    # 引擎统一到二进制（老版本没有 ENGINE 键，缺省就是 bin，这里补上便于 WebUI 显示）
    if grep -q '^ENGINE=' "$MODPATH/powerd.conf" 2>/dev/null; then
      sed -i 's/^ENGINE=.*/ENGINE=bin/' "$MODPATH/powerd.conf" 2>/dev/null
    else
      printf 'ENGINE=bin\n' >> "$MODPATH/powerd.conf" 2>/dev/null
    fi
    ui_print "  已按 v1.2.8 新默认改为：基础限频 + 二进制引擎（原模式见 powerd.conf.prev）"
    cp -f "$OLD_DIR/powerd.conf" "$MODPATH/powerd.conf.prev" 2>/dev/null
  fi

  # ── v1.2.11 迁移：关闭「后台保活」游戏态判定 ───────────────────────────
  # GAME_KEEP_BG=1（旧默认）会让游戏退出后进程残留时永远退不出游戏态：
  # 频率锁在解锁后的最高值、限频完全不生效。新版默认改为 0，老配置一并改掉。
  if [ "$_old_code" -lt 1300 ]; then
    # 只在值仍是旧默认（1 / 900）时才迁移：用户手调过的值（例如 500）必须尊重，
    # 从 1297-1299 升级上来、之后又自己改过的也会走到这里，不能一刀切覆盖。
    _mig=0
    if grep -q '^GAME_KEEP_BG=1$' "$MODPATH/powerd.conf" 2>/dev/null; then
      sed -i 's/^GAME_KEEP_BG=.*/GAME_KEEP_BG=0/' "$MODPATH/powerd.conf" 2>/dev/null
      _mig=1
    fi
    if grep -q '^GAME_BG_OOM_MAX=900$' "$MODPATH/powerd.conf" 2>/dev/null; then
      sed -i 's/^GAME_BG_OOM_MAX=.*/GAME_BG_OOM_MAX=200/' "$MODPATH/powerd.conf" 2>/dev/null
      _mig=1
    fi
    if [ "$_mig" = "1" ]; then
      [ -f "$MODPATH/powerd.conf.prev" ] || cp -f "$OLD_DIR/powerd.conf" "$MODPATH/powerd.conf.prev" 2>/dev/null
      ui_print "  已关闭后台保活判定（GAME_KEEP_BG=0 / OOM 阈值 200）"
      ui_print "  —— 修复退出游戏后频率不回退；原配置见 powerd.conf.prev"
    fi
  fi
fi
# merge user-added game packages from the previous install
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/games.txt" ]; then
  added=0
  while IFS= read -r line || [ -n "$line" ]; do
    line=$(printf '%s' "$line" | tr -d '\r')
    case "$line" in ''|'#'*) continue ;; esac
    pkg=${line%%[ 	]*}
    [ -n "$pkg" ] || continue
    grep -q -F -x -- "$pkg" "$MODPATH/games.txt" 2>/dev/null && continue
    printf '%s\n' "$pkg" >> "$MODPATH/games.txt"; added=$((added+1))
  done < "$OLD_DIR/games.txt"
  [ "$added" -gt 0 ] && ui_print "  合并旧 games.txt (+${added} 条自定义游戏)"
fi
# ── 清理旧版本残留（v1.2.5 shell 守护 / v1.2.6 早期命名）──────────────
# 1) 先停掉还在跑的旧守护：老 shell 版会占着 powerd.lock，
#    不清掉的话新 C++ 二进制启动时会一直报 "daemon already running"。
_old_pids=""
for _p in /proc/[0-9]*; do
  [ -r "$_p/cmdline" ] || continue
  _c=$(tr '\000' ' ' < "$_p/cmdline" 2>/dev/null)
  case "$_c" in
    *powerd_freqcap/powerd.sh*|*powerd_freqcap/bin/powerd*|*powerd_freqcap/bin/powerd-core*|*powerd_freqcap/shell/powerd.sh*|*powerd_freqcap/deep_sleep.sh*)
      _pid=${_p#/proc/}
      [ "$_pid" = "$$" ] && continue
      _old_pids="$_old_pids $_pid"
      ;;
  esac
done
if [ -n "$_old_pids" ]; then
  # 先 SIGTERM 让它走完整清理：旧守护要逐个把 CPU/GPU 簇的 scaling_max_freq
  # 恢复成原值，节点多的时候超过 10 秒。原来只等 2 秒就 -9，清理被中断，
  # 升级完会看到【频率停在封顶值上】。
  for _pid in $_old_pids; do kill "$_pid" 2>/dev/null; done
  _w=0
  while [ "$_w" -lt 20 ]; do
    _still=0
    for _pid in $_old_pids; do [ -d "/proc/$_pid" ] && _still=1; done
    [ "$_still" = "0" ] && break
    sleep 1
    _w=$((_w + 1))
  done
  for _pid in $_old_pids; do [ -d "/proc/$_pid" ] && kill -9 "$_pid" 2>/dev/null; done
  ui_print "  已停止旧版守护进程 $(echo $_old_pids | wc -w) 个（等 ${_w}s 完成频率还原）"
fi
# 2) 锁/暂停/状态文件：陈旧 pid 会导致新版本拒绝启动
rm -rf "$MODPATH/powerd.lock" "$MODPATH/pause" 2>/dev/null
rm -f "$MODPATH/state" 2>/dev/null
# 账本 powerd.conf.originals 绝对不要删：里面是上次异常退出时被封顶的 CPU 原始频率，
# 新守护启动时会按它还原。删掉就等于把频率永久留在封顶值上（旧版这里删过）。
# run/ 同理：里面是 min / GPU / governor / 节点权限 / 深睡的恢复账本。
# 只清临时状态，账本从旧模块目录带过来；否则升级时 SIGKILL 旧守护后就永久丢失恢复依据。
rm -rf "$MODPATH/run" 2>/dev/null
mkdir -p "$MODPATH/run" 2>/dev/null
if [ -n "$OLD_DIR" ] && [ -d "$OLD_DIR/run" ]; then
  _kept=0
  for _f in aux_min.saved fas_min.saved takeover_min.saved gov.saved gpu.saved \
            gov_param.saved gov_tune.saved game_perms.saved ds_snap.conf; do
    if [ -f "$OLD_DIR/run/$_f" ]; then
      cp -f "$OLD_DIR/run/$_f" "$MODPATH/run/$_f" 2>/dev/null && _kept=$((_kept + 1))
    fi
  done
  [ "$_kept" -gt 0 ] && ui_print "  已保留 $_kept 个异常退出恢复账本（min/GPU/调速器/权限）"
fi
# 3) 旧版本遗留的可执行/脚本（新包里已不存在对应功能）
rm -f "$MODPATH/bin/powerd-core" "$MODPATH/bin/powerd-core-android-arm64" 2>/dev/null
rm -f "$MODPATH/system/bin/chkfreq.sh" "$MODPATH/system/bin/cpu_gpu_probe.sh" 2>/dev/null
rm -f "$MODPATH/action.sh" 2>/dev/null
rmdir "$MODPATH/system/bin" "$MODPATH/system" 2>/dev/null
# 4) 上一轮异常退出留下的封顶：记一笔，新守护启动时会按账本还原
if [ -f "$OLD_DIR/powerd.conf.originals" ]; then
  cp -f "$OLD_DIR/powerd.conf.originals" "$MODPATH/powerd.conf.originals" 2>/dev/null
  ui_print "  检测到上次未正常退出，开机将按账本还原被封顶的频率"
fi

# 保留用户自建的 SoC 基线（profiles/<SoC>.toml），只覆盖包内自带的
if [ -n "$OLD_DIR" ] && [ -d "$OLD_DIR/profiles" ]; then
  for _f in "$OLD_DIR"/profiles/*.toml; do
    [ -f "$_f" ] || continue
    _b=$(basename "$_f")
    [ -f "$MODPATH/profiles/$_b" ] && continue   # 包内自带的不覆盖
    cp -f "$_f" "$MODPATH/profiles/$_b" 2>/dev/null
  done
fi

# strip CR from data files
for _f in "$MODPATH/games.txt" "$MODPATH/powerd.conf"; do
  [ -f "$_f" ] || continue
  tr -d '\r' < "$_f" > "${_f}.lf" 2>/dev/null && mv -f "${_f}.lf" "$_f"
done
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/service.sh"                0 0 0755
set_perm "$MODPATH/powerd.sh"                 0 0 0755
set_perm "$MODPATH/uninstall.sh"              0 0 0755
# shell 引擎（ENGINE=sh 时由 powerd.sh 分发器调用）
set_perm_recursive "$MODPATH/shell" 0 0 0755 0755
set_perm "$MODPATH/post-fs-data.sh"           0 0 0755
set_perm "$MODPATH/tools.sh"                 0 0 0755
set_perm "$MODPATH/webroot/api.sh"            0 0 0755
set_perm "$MODPATH/bin/powerd"           0 0 0755
# 升级自 v1.2.6 早期包时清理旧命名的二进制品
rm -f "$MODPATH/bin/powerd-core" 2>/dev/null
set_perm "$MODPATH/bin/fas-rs"                0 0 0755
set_perm "$MODPATH/bin/apkicon"               0 0 0755
set_perm "$MODPATH/bin/applabel.dex"          0 0 0644
# ── 深度睡眠：保留旧配置 + 按 SOC 内置名单给本机已安装的包写 white= ──
DS_CONF="$MODPATH/dsleep.conf"
W_NEW="$MODPATH/ds_white.conf"
W_BASE="$MODPATH/ds_white.base.txt"
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/dsleep.conf" ]; then
  cp -f "$OLD_DIR/dsleep.conf" "$DS_CONF" 2>/dev/null
  ui_print "  保留现有 dsleep.conf（深睡名单/开关不重置）"
fi
if [ -f "$DS_CONF" ] && [ -f "$W_NEW" ]; then
  pm list packages 2>/dev/null | sed 's/^package://' | tr -d '\r' | grep -v '^$' | sort -u > "$MODPATH/.winst"
  if [ -s "$MODPATH/.winst" ]; then
    sed -n 's/^[[:space:]]*\([A-Za-z0-9_][A-Za-z0-9_.]*\).*/\1/p' "$W_NEW" | grep -v '^$' | sort -u > "$MODPATH/.wnew"
    if [ -f "$W_BASE" ]; then
      sed -n 's/^[[:space:]]*\([A-Za-z0-9_][A-Za-z0-9_.]*\).*/\1/p' "$W_BASE" | grep -v '^$' | sort -u > "$MODPATH/.wold"
    else
      : > "$MODPATH/.wold"
    fi
    # 上游清单删掉的包：只撤 white= 整行
    grep -Fxv -f "$MODPATH/.wnew" "$MODPATH/.wold" > "$MODPATH/.wdel" 2>/dev/null || : > "$MODPATH/.wdel"
    _nr=0
    while read -r _p; do
      case "$_p" in ''|*[!A-Za-z0-9._]*) continue ;; esac
      grep -Fxv -- "white=$_p" "$DS_CONF" > "$DS_CONF.rm" 2>/dev/null && mv -f "$DS_CONF.rm" "$DS_CONF" && _nr=$((_nr + 1))
    done < "$MODPATH/.wdel"
    [ "$_nr" -gt 0 ] && ui_print "  深睡豁免已撤下：$_nr 个（新版名单移除）"
    # 新增的包：只写本机已安装、且尚未写过 white= 的
    grep -Fxv -f "$MODPATH/.wold" "$MODPATH/.wnew" > "$MODPATH/.wadd" 2>/dev/null || : > "$MODPATH/.wadd"
    _nw=0
    _last=$(tail -c 1 "$DS_CONF" 2>/dev/null)
    [ -z "$_last" ] || [ "$_last" = "
" ] || printf '\n' >> "$DS_CONF"
    while read -r _p; do
      case "$_p" in ''|*[!A-Za-z0-9._]*) continue ;; esac
      grep -Fxq -- "$_p" "$MODPATH/.winst" 2>/dev/null || continue
      grep -Fxq -- "white=$_p" "$DS_CONF" 2>/dev/null && continue
      printf 'white=%s\n' "$_p" >> "$DS_CONF" 2>/dev/null && _nw=$((_nw + 1))
    done < "$MODPATH/.wadd"
    cp -f "$W_NEW" "$W_BASE" 2>/dev/null
    [ "$_nw" -gt 0 ] && ui_print "  深睡永久豁免已加入：$_nw 个（通讯/音乐/健康等，可删）"
  fi
  rm -f "$MODPATH/.winst" "$MODPATH/.wnew" "$MODPATH/.wold" "$MODPATH/.wadd" "$MODPATH/.wdel" "$DS_CONF.rm" 2>/dev/null
fi

# ── v1.3.2：前台检测合并 + 场景热重载 + 深睡 v2 ────────────────────────
_old_code=0
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/module.prop" ]; then
  _oc=$(sed -n 's/^versionCode=//p' "$OLD_DIR/module.prop" 2>/dev/null | tr -d ' \r' | head -1)
  case "$_oc" in ''|*[!0-9]*) ;; *) _old_code=$_oc ;; esac
fi
if [ -f "$MODPATH/powerd.conf" ]; then
  if ! grep -q '^AUX_SAMPLE_MS=' "$MODPATH/powerd.conf" 2>/dev/null; then
    printf 'AUX_SAMPLE_MS=500\n' >> "$MODPATH/powerd.conf"
    ui_print "  已加入 AUX_SAMPLE_MS=500（状态/场景刷新 0.5 秒）"
  fi
  _dwell=$(sed -n 's/^SCENE_MIN_DWELL_SEC=//p' "$MODPATH/powerd.conf" 2>/dev/null | tr -d ' \r' | tail -1)
  case "$_dwell" in
    '') printf 'SCENE_MIN_DWELL_SEC=0\n' >> "$MODPATH/powerd.conf"
        ui_print "  已加入 SCENE_MIN_DWELL_SEC=0（场景立即切换）" ;;
    10) if [ "$_old_code" -lt 1304 ]; then
          sed -i 's/^SCENE_MIN_DWELL_SEC=.*/SCENE_MIN_DWELL_SEC=0/' "$MODPATH/powerd.conf"
          ui_print "  旧默认场景驻留 10s 改为 0（自定义值不动）"
        fi ;;
  esac
fi
# 清理旧版本/手工调试留下的独立前台守护与 shim
rm -f /data/adb/service.d/zz_freqcap_fgd.sh /data/adb/service.d/zz_freqcap_fgd.sh.disabled 2>/dev/null
rm -f "$MODPATH/fgd" "$MODPATH/libfgshim.so" "$MODPATH/fgline.sh" 2>/dev/null

# 内置 APP：刷入时直接安装（Magisk/KernelSU 刷入环境里 pm 可用）
APP_APK="$MODPATH/app/freqcap.apk"
APP_PKG=com.ktwo.freqcap
if [ -f "$APP_APK" ]; then
  set_perm "$APP_APK" 0 0 0644
  _want=$(tr -d '\r\n ' < "$MODPATH/app/version" 2>/dev/null)
  case "$_want" in ''|*[!0-9]*) _want=0 ;; esac
  _have=$(dumpsys package "$APP_PKG" 2>/dev/null | sed -n 's/.*versionCode=\([0-9]*\).*/\1/p' | head -1)
  case "$_have" in ''|*[!0-9]*) _have=0 ;; esac
  if command -v pm >/dev/null 2>&1; then
    if [ "$_have" -ge "$_want" ] && [ "$_have" -gt 0 ]; then
      ui_print "  已内置 APP：设备版本 $_have ≥ 包内 $_want，跳过安装"
    elif pm install -r -d "$APP_APK" >/dev/null 2>&1; then
      ui_print "  已内置 APP 并安装完成（v$(tr -d '\r\n ' < "$MODPATH/app/version_name" 2>/dev/null)）"
    else
      ui_print "  ! 内置 APP 自动安装失败，开机后会自动重试一次"
      ui_print "    手动安装：$APP_APK"
    fi
  else
    ui_print "  ! 当前刷入环境没有 pm，APP 将在开机后自动安装"
  fi
fi
_pver=$(sed -n 's/^version=//p' "$MODPATH/module.prop" 2>/dev/null | tr -d ' \r' | head -1)
[ -n "$_pver" ] || _pver="unknown"
# 前台检测组件（自带无障碍服务，写入 /sdcard/Android/FreqCap/topapp.txt）
# 之前前台依赖 Kin App 的推送；现在把服务收进本模块自己的组件，不再依赖第三方 App。
APP_A11Y="$MODPATH/app/freqcap-a11y.apk"
if [ -f "$APP_A11Y" ]; then
  set_perm "$APP_A11Y" 0 0 0644
  if command -v pm >/dev/null 2>&1; then
    if pm install -r -d "$APP_A11Y" >/dev/null 2>&1; then
      ui_print "  已安装前台检测组件（需在 设置→无障碍 里启用「限频前台检测」）"
    else
      ui_print "  ! 前台检测组件安装失败，开机后会自动重试"
    fi
  fi
fi

ui_print "  已安装 powerd $_pver（ARM64）"

ui_print "  日志: $MODPATH/powerd.log"
