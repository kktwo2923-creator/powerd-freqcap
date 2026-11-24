#!/bin/sh
# 生成可装进模块的 aarch64 静态二进制（无 NDK 时的兜底路径）
#
# 为什么用静态：模块里 bin/powerd 必须能在 Android(bionic) 上跑。
#   * 首选：build-android.sh + NDK（clang --target=aarch64-linux-android，产 bionic 静态 ELF）
#   * 兜底：本脚本 -static 出 glibc 静态 ELF —— 没有动态段、不依赖 ld-linux/libc.so，
#     内核直接 exec 即可；程序里所有 shell 调用都走 shell_popen（优先 /system/bin/sh），
#     不依赖 glibc 的 popen(/bin/sh)，因此 Android 上可用。
# 产物可用 readelf -d 校验：应输出「There is no dynamic section in this file.」
set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$ROOT/build-android/powerd}
BIN="-B/usr/libexec/gcc/aarch64-linux-gnu/13/ -B/usr/lib/gcc/aarch64-linux-gnu/13/ -B/usr/bin/"
INC="-isystem /usr/include/c++/13 -isystem /usr/include/aarch64-linux-gnu/c++/13 -isystem /usr/include/c++/13/backward"
mkdir -p "$(dirname "$OUT")"
SRC=$(ls "$ROOT"/src/*.cpp)
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static \
  -I"$ROOT/include" $BIN $INC $SRC -o "$OUT"
strip --strip-all "$OUT" 2>/dev/null || true
if readelf -d "$OUT" 2>/dev/null | grep -q NEEDED; then
  echo "警告：产物仍有动态依赖，Android 上可能起不来" >&2
else
  echo "静态 ELF：无动态段"
fi
ls -la "$OUT"
echo "已生成 $OUT"
