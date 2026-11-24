#!/system/bin/sh
# Install-time customization: keep user config, merge game list, set permissions.
MODID=powerd_freqcap
OLD_DIR=""
for _c in "/data/adb/modules/$MODID" "/data/adb/modules_update/$MODID" "/data/adb/ap/modules/$MODID" "/data/adb/ksu/modules/$MODID"; do
  if [ -d "$_c" ] && [ "$_c" != "$MODPATH" ]; then OLD_DIR="$_c"; break; fi
done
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
    *powerd_freqcap/powerd.sh*|*powerd_freqcap/bin/powerd*|*powerd_freqcap/bin/powerd-core*|*powerd_freqcap/watchdog.sh*|*powerd_freqcap/shell/powerd.sh*)
      _pid=${_p#/proc/}
      [ "$_pid" = "$$" ] && continue
      _old_pids="$_old_pids $_pid"
      ;;
  esac
done
if [ -n "$_old_pids" ]; then
  for _pid in $_old_pids; do kill "$_pid" 2>/dev/null; done
  sleep 2
  for _pid in $_old_pids; do kill -9 "$_pid" 2>/dev/null; done
  ui_print "  已停止旧版守护进程：$(echo $_old_pids | wc -w) 个"
fi
# 2) 锁/暂停/状态文件：陈旧 pid 会导致新版本拒绝启动
rm -rf "$MODPATH/powerd.lock" "$MODPATH/pause" 2>/dev/null
rm -f "$MODPATH/state" "$MODPATH/powerd.conf.originals" 2>/dev/null
rm -rf "$MODPATH/run" 2>/dev/null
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
set_perm "$MODPATH/watchdog.sh"             0 0 0755
# shell 引擎（ENGINE=sh 时由 powerd.sh 分发器调用）
set_perm_recursive "$MODPATH/shell" 0 0 0755 0755
set_perm "$MODPATH/post-fs-data.sh"           0 0 0755
set_perm "$MODPATH/backup-before-install.sh"  0 0 0755
set_perm "$MODPATH/rollback.sh"              0 0 0755
set_perm "$MODPATH/webroot/api.sh"            0 0 0755
set_perm "$MODPATH/bin/powerd"           0 0 0755
# 升级自 v1.2.6 早期包时清理旧命名的二进制品
rm -f "$MODPATH/bin/powerd-core" 2>/dev/null
set_perm "$MODPATH/bin/fas-rs"                0 0 0755
set_perm "$MODPATH/bin/apkicon"               0 0 0755
set_perm "$MODPATH/bin/applabel.dex"          0 0 0644
# ── 深度睡眠：保留旧配置 + 按 SOC 内置名单给本机已安装的包写 white= ──
DS_CONF="$MODPATH/dsleep.conf"
W_NEW="$MODPATH/ds_white.txt"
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
ui_print "  已安装 powerd v1.2.8fix（ARM64）"

ui_print "  日志: $MODPATH/powerd.log"
