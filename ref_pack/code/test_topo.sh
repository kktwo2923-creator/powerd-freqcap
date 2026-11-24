#!/system/bin/sh
# test_topo.sh —— 用假 sysfs 验证 topo_probe.sh（不需要真机）
# 用法: sh test_topo.sh

HERE=${0%/*}
[ "$HERE" = "$0" ] && HERE=.
P="$HERE/topo_probe.sh"
T=/tmp/topo_test
pass=0; fail=0

mk_policy() { # $1=base $2=policy $3=cpus $4=maxf [$5=table]
    d="$1/$2"; mkdir -p "$d"
    printf '%s\n' "$3" > "$d/related_cpus"
    printf '%s\n' "$4" > "$d/cpuinfo_max_freq"
    if [ "${5:-1}" = "1" ]; then
        printf '%s\n' "300000 800000 1200000 1800000 $4" > "$d/scaling_available_frequencies"
    fi
}

check() { # $1=name $2=expect_ok $3=dir $4=strict
    out=$(TOPO_ONLINE_FILE="$3/online" TOPO_REQUIRE_TABLE="${TOPO_REQUIRE_TABLE:-1}" sh "$P" probe "$3" "${4:-0}" 2>&1)
    got=$(printf '%s\n' "$out" | sed -n 's/^topo_ok=//p' | head -1)
    if [ "$got" = "$2" ]; then
        pass=$((pass+1)); echo "PASS  $1  (ok=$got)"
    else
        fail=$((fail+1)); echo "FAIL  $1  期望 ok=$2 实际 ok=$got"
        printf '%s\n' "$out" | sed 's/^/        /'
    fi
}

rm -rf "$T"; mkdir -p "$T"

# case1 正常三簇（2+3+1 核）
B="$T/c1"; mkdir -p "$B"; printf '0-7\n' > "$B/online"
mk_policy "$B" policy0 "0-3" 1800000
mk_policy "$B" policy4 "4-6" 2600000
mk_policy "$B" policy7 "7"   3200000
check "正常三簇" 1 "$B"

# case2 缺一个 policy（4/5/6 无归属）
B="$T/c2"; mkdir -p "$B"; printf '0-7\n' > "$B/online"
mk_policy "$B" policy0 "0-3" 1800000
mk_policy "$B" policy7 "7"   3200000
check "缺 policy（严格）" 0 "$B" 1
check "缺 policy（灰度放行）" 1 "$B" 0

# case3 中/大核共用 policy（两簇机型）
B="$T/c3"; mkdir -p "$B"; printf '0-7\n' > "$B/online"
mk_policy "$B" policy0 "0-6" 2600000
mk_policy "$B" policy7 "7"   3200000
check "两簇机型" 1 "$B"

# case4 频点表缺失
B="$T/c4"; mkdir -p "$B"; printf '0-7\n' > "$B/online"
mk_policy "$B" policy0 "0-3" 1800000
mk_policy "$B" policy4 "4-6" 2600000 0
mk_policy "$B" policy7 "7"   3200000
check "频点表缺失（严格）" 0 "$B" 1
TOPO_REQUIRE_TABLE=0 check "频点表缺失（放宽）" 1 "$B" 0

# case5 CPU 重叠
B="$T/c5"; mkdir -p "$B"; printf '0-7\n' > "$B/online"
mk_policy "$B" policy0 "0-3" 1800000
mk_policy "$B" policy4 "3-6" 2600000
mk_policy "$B" policy7 "7"   3200000
check "CPU 重叠" 0 "$B" 1

# case6 maxf 标称 vs 可用
B="$T/c6"; mkdir -p "$B/policy0"
printf '0-3\n' > "$B/policy0/related_cpus"
printf '3000000\n' > "$B/policy0/cpuinfo_max_freq"          # 标称 3.0GHz
printf '300000 1200000 2600000\n' > "$B/policy0/scaling_available_frequencies"  # 实际最高 2.6
got=$(sh "$P" maxf "$B/policy0")
if [ "$got" = "2600000 avail" ]; then pass=$((pass+1)); echo "PASS  maxf 以 available 为准  ($got)"
else fail=$((fail+1)); echo "FAIL  maxf 期望 '2600000 avail' 实际 '$got'"; fi

# case7 HW_CAPS 对账
B="$T/c7"; mkdir -p "$B"
mk_policy "$B" policy0 "0-3" 1800000
mk_policy "$B" policy7 "7"   3200000
out=$(sh "$P" audit "$B" "policy0:1800000 policy7:3200000" 2>&1)
case "$out" in *hwcap_ok=1*) pass=$((pass+1)); echo "PASS  HW_CAPS 名称与频点都对";;
               *) fail=$((fail+1)); echo "FAIL  HW_CAPS 对账 输出: $out";; esac
out=$(sh "$P" audit "$B" "policy6:4608000" 2>&1)
case "$out" in *hwcap_miss=policy6*) pass=$((pass+1)); echo "PASS  HW_CAPS 名字不存在被点名";;
               *) fail=$((fail+1)); echo "FAIL  HW_CAPS 名字不存在 输出: $out";; esac
out=$(sh "$P" audit "$B" "policy7:9999999" 2>&1)
case "$out" in *hwcap_not_in_table=policy7:9999999*) pass=$((pass+1)); echo "PASS  HW_CAPS 覆盖值不在频点表被点名";;
               *) fail=$((fail+1)); echo "FAIL  HW_CAPS 值不在表 输出: $out";; esac

echo "----"
echo "通过 $pass 项，失败 $fail 项"
[ "$fail" = 0 ]
