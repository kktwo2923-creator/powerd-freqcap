#!/bin/sh
# dore 引擎本地构建 + 单测（g++ 直编；本机 cmake 前缀坏了，且 gcc 内置搜索路径异常，故显式补 -B/-isystem）
set -e
D=${1:-/storage/emulated/0/3/限频/dore}
OUT=${2:-/root/workspace/out}
BIN="-B/usr/libexec/gcc/aarch64-linux-gnu/13/ -B/usr/lib/gcc/aarch64-linux-gnu/13/ -B/usr/bin/"
INC="-isystem /usr/include/c++/13 -isystem /usr/include/aarch64-linux-gnu/c++/13 -isystem /usr/include/c++/13/backward"
FLAGS="-std=c++17 -O1 -g -Wall -Wextra -Wpedantic -I$D/include $BIN $INC"
rm -rf "$OUT"; mkdir -p "$OUT"
LIB=""
for f in "$D"/src/*.cpp; do
  case "$f" in */main.cpp) continue;; esac
  o="$OUT/$(basename "$f" .cpp).o"
  g++ $FLAGS -c "$f" -o "$o" 2>>"$OUT/build.log" || { echo "CC FAIL $f"; exit 1; }
  LIB="$LIB $o"
done
g++ $FLAGS "$D/src/main.cpp" $LIB -o "$OUT/powerd-core" 2>>"$OUT/build.log" || { echo "LINK FAIL powerd-core"; exit 1; }
echo "OK powerd-core"
rc=0
for t in "$D"/tests/test_*.cpp; do
  n=$(basename "$t" .cpp)
  if g++ $FLAGS "$t" $LIB -o "$OUT/$n" 2>>"$OUT/build.log"; then
    if "$OUT/$n" >"$OUT/$n.log" 2>&1; then echo "PASS $n"; else echo "FAIL $n: $(grep -m3 -E 'FAIL|Assertion|assert' "$OUT/$n.log" | head -3 | tr '\n' ' ')"; rc=1; fi
  else
    echo "BUILD-FAIL $n"; rc=1
  fi
done
exit $rc
