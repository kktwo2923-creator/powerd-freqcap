#!/bin/sh
# 交叉编译 Android aarch64 版 bin/powerd（模块里装的就是它）。
# 本机（aarch64 glibc 容器）没有 NDK，必须在 x86_64 的 Linux/Windows 上加 NDK 编译。
#
# 用法:
#   ANDROID_NDK_HOME=/opt/android-ndk ./build-android.sh [输出路径]
# 依赖: $ANDROID_NDK_HOME/toolchains/llvm/prebuilt/<host>/bin/clang++
set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$ROOT/build-android/powerd}
NDK="${ANDROID_NDK_HOME:-${NDK:-}}"
[ -n "$NDK" ] || { echo "请设置 ANDROID_NDK_HOME（或 NDK）指向 NDK 目录"; exit 1; }
HOST=""
for h in linux-x86_64 darwin-x86_64 windows-x86_64 linux-aarch64; do
  [ -d "$NDK/toolchains/llvm/prebuilt/$h" ] && HOST="$h" && break
done
[ -n "$HOST" ] || { echo "NDK 内找不到 toolchains/llvm/prebuilt/*"; exit 1; }
CXX="$NDK/toolchains/llvm/prebuilt/$HOST/bin/clang++"
[ -x "$CXX" ] || CXX="$CXX.exe"
[ -x "$CXX" ] || { echo "找不到 clang++: $CXX"; exit 1; }

API=26
SRC=$(ls "$ROOT"/src/*.cpp | grep -v '/main\.cpp\.bak')
mkdir -p "$(dirname "$OUT")"
# -static-libstdc++：避免依赖目标机是否存在 libc++_shared.so；Android 上 libc++ 是静态链接的
"$CXX" --target=aarch64-linux-android$API -std=c++17 -O2 -Wall -Wextra -Wpedantic \
  -fPIE -pie -static-libstdc++ -DNDEBUG \
  -I"$ROOT/include" $SRC -o "$OUT"
"${NDK_STRIP:-$NDK/toolchains/llvm/prebuilt/$HOST/bin/llvm-strip}" --strip-all "$OUT" 2>/dev/null || true
echo "已生成 $OUT"
file "$OUT" 2>/dev/null || true
