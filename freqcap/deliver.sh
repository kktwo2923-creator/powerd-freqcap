#!/bin/sh
# 构建产物 → 交付目录，并打印校验信息
set -e
OUT=/var/minis/workspace/freqcap/out
mkdir -p "$OUT"
SRC=/root/freqcap/app/build/outputs/apk/release
[ -d "$SRC" ] || SRC=/root/freqcap/app/build/outputs/apk/debug
for f in "$SRC"/*.apk; do
  [ -f "$f" ] || continue
  b=$(basename "$f")
  cp -f "$f" "$OUT/自适配动态限频_$b"
  cp -f "$f" /root/apk/自适配动态限频.apk 2>/dev/null || true
  echo "== $b"
  ls -l "$OUT/自适配动态限频_$b" | awk '{print "  size:", $5}'
  sha256sum "$OUT/自适配动态限频_$b"
done
