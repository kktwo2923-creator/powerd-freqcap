#!/system/bin/sh
# KTU SoC preset lookup.  This is a sourceable POSIX sh fragment.
# It has no side effects: ktu_soc_profile only reads getprop/sysfs and prints a row.

# Count online/present CPU ids without relying on an adapt directory.  Tests may
# replace either this private worker or ktu_soc_core_count with a mock.
_ktu_soc_core_count() {
  _ktu_core_n=0
  for _ktu_core_path in /sys/devices/system/cpu/cpu[0-9]*; do
    [ -d "$_ktu_core_path" ] || continue
    case "${_ktu_core_path##*/}" in
      cpu[0-9]*) _ktu_core_n=$((_ktu_core_n + 1)) ;;
    esac
  done
  if [ "$_ktu_core_n" -gt 0 ]; then
    printf '%s\n' "$_ktu_core_n"
    return 0
  fi
  if [ -r /sys/devices/system/cpu/present ]; then
    awk -F, '
      function add_range(s, a, n) {
        if (s ~ /^[0-9]+-[0-9]+$/) {
          split(s, a, "-")
          if ((a[2] + 0) >= (a[1] + 0)) n += a[2] - a[1] + 1
        } else if (s ~ /^[0-9]+$/) n++
        return n
      }
      { for (i = 1; i <= NF; i++) n = add_range($i, a, n) }
      END { print n + 0 }
    ' /sys/devices/system/cpu/present 2>/dev/null
  fi
}

ktu_soc_core_count() {
  _ktu_soc_core_count
}

# Convert a property value to one of the inline profile ids.  Explicit SM/MT
# tokens are examined before aliases, and an unknown explicit token poisons the
# whole value.  Thus "SM9999 SUN" stays generic and "SUN SM8850" is SM8850.
_ktu_soc_profile_from_raw() {
  _ktu_soc_upper=$(printf '%s' "$1" | LC_ALL=C tr 'a-z' 'A-Z' | tr -d '\r')
  case "$_ktu_soc_upper" in
    *SM8350-AC*|*SM8350_AC*|*SM8350AC*) printf '%s\n' _unknown; return 0 ;;
  esac
  _ktu_soc_tokens=$(printf '%s' "$_ktu_soc_upper" | LC_ALL=C tr -c 'A-Z0-9' ' ')
  _ktu_soc_explicit=
  for _ktu_soc_token in $_ktu_soc_tokens; do
    case "$_ktu_soc_token" in
      SM[0-9][0-9][0-9][0-9]|SM[0-9][0-9][0-9][0-9]AB|SM[0-9][0-9][0-9][0-9]AC|SM[0-9][0-9][0-9][0-9]P|SM[0-9][0-9][0-9][0-9]S|MT[0-9][0-9][0-9][0-9]|MT[0-9][0-9][0-9][0-9][A-Z]) ;;
      SM[0-9]*|MT[0-9]*) printf '%s\n' _unknown; return 0 ;;
    esac
    case "$_ktu_soc_token" in
      SM8350) _ktu_soc_explicit=sm8350 ;;
      SM8250|SM8250AB|SM8250AC) _ktu_soc_explicit=sm8250 ;;
      SM8350[A-Z]*) printf '%s\n' _unknown; return 0 ;;
      SM7475|SM7475[A-Z]*) _ktu_soc_explicit=sm7475 ;;
      SM7675|SM7675[A-Z]*) _ktu_soc_explicit=sm7675 ;;
      SM7750|SM7750[A-Z]*) _ktu_soc_explicit=sm7750 ;;
      SM8450|SM8450[A-Z]*) _ktu_soc_explicit=sm8450 ;;
      SM8475|SM8475[A-Z]*) _ktu_soc_explicit=sm8475 ;;
      SM8550|SM8550[A-Z]*) _ktu_soc_explicit=sm8550 ;;
      SM8635|SM8635[A-Z]*) _ktu_soc_explicit=sm8635 ;;
      SM8650|SM8650[A-Z]*) _ktu_soc_explicit=sm8650 ;;
      SM8735|SM8735[A-Z]*) _ktu_soc_explicit=sm8735 ;;
      SM8750|SM8750[A-Z]*) _ktu_soc_explicit=sm8750 ;;
      SM8845|SM8845[A-Z]*) _ktu_soc_explicit=sm8845 ;;
      SM8850|SM8850[A-Z]*) _ktu_soc_explicit=sm8850 ;;
      SM8975|SM8975[A-Z]*) _ktu_soc_explicit=sm8975 ;;
      MT6893|MT6893[A-Z]*) _ktu_soc_explicit=mt6893 ;;
      MT6895|MT6895[A-Z]*) _ktu_soc_explicit=mt6895 ;;
      MT6897|MT6897[A-Z]*) _ktu_soc_explicit=mt6897 ;;
      MT6899|MT6899[A-Z]*) _ktu_soc_explicit=mt6899 ;;
      MT6983|MT6983[A-Z]*) _ktu_soc_explicit=mt6983 ;;
      MT6985|MT6985[A-Z]*) _ktu_soc_explicit=mt6985 ;;
      MT6989|MT6989[A-Z]*) _ktu_soc_explicit=mt6989 ;;
      MT6991|MT6991[A-Z]*) _ktu_soc_explicit=mt6991 ;;
      MT6993|MT6993[A-Z]*) _ktu_soc_explicit=mt6993 ;;
      MT6995|MT6995[A-Z]*) _ktu_soc_explicit=mt6995 ;;
      SM[0-9]*|MT[0-9]*) printf '%s\n' _unknown; return 0 ;;
    esac
  done
  [ -n "$_ktu_soc_explicit" ] && { printf '%s\n' "$_ktu_soc_explicit"; return 0; }
  # Aliases are exact values (apart from the documented XRING O1 spelling),
  # never arbitrary tokens inside an unknown product string.
  case "$_ktu_soc_upper" in
    CANOE) printf '%s\n' sm8850 ;;
    SUN) printf '%s\n' sm8750 ;;
    GS|GS301|ZUMA|S5P9865) printf '%s\n' gs301 ;;
    O1|O1ASIC|O1_ASIC|XRINGO1|XRING\ O1) printf '%s\n' o1_asic ;;
    LAHAINA) printf '%s\n' sm8350 ;;
    KONA) printf '%s\n' sm8250 ;;
    KALAMA) printf '%s\n' sm8550 ;;
    PINEAPPLE) printf '%s\n' sm8650 ;;
    CAPE) printf '%s\n' sm8475 ;;
    TUNA) printf '%s\n' sm8735 ;;
  esac
}

# PROFILE_ID BIG MID2 MID LITTLE GPU.  Values are copied from soc/adapt/*.conf
# so runtime lookup remains independent of the source adapt directory.
_ktu_soc_profile_row() {
  case "$1:$2" in
    _generic:save) printf '%s\n' '_generic 62 67 70 80 49' ;;
    _generic:balanced) printf '%s\n' '_generic 75 79 81 90 62' ;;
    gs301:save) printf '%s\n' 'gs301 65 0 66 91 48' ;;
    gs301:balanced) printf '%s\n' 'gs301 74 0 78 100 58' ;;
    mt6893:save) printf '%s\n' 'mt6893 76 0 76 90 49' ;;
    mt6893:balanced) printf '%s\n' 'mt6893 87 0 91 100 63' ;;
    mt6895:save) printf '%s\n' 'mt6895 80 0 0 90 48' ;;
    mt6895:balanced) printf '%s\n' 'mt6895 90 0 0 100 60' ;;
    mt6897:save) printf '%s\n' 'mt6897 72 0 72 82 31' ;;
    mt6897:balanced) printf '%s\n' 'mt6897 79 0 83 88 38' ;;
    mt6899:save) printf '%s\n' 'mt6899 65 0 65 86 32' ;;
    mt6899:balanced) printf '%s\n' 'mt6899 80 0 83 100 40' ;;
    mt6983:save) printf '%s\n' 'mt6983 69 0 74 83 56' ;;
    mt6983:balanced) printf '%s\n' 'mt6983 79 0 84 89 66' ;;
    mt6985:save) printf '%s\n' 'mt6985 63 0 70 89 36' ;;
    mt6985:balanced) printf '%s\n' 'mt6985 76 0 84 96 45' ;;
    mt6989:save) printf '%s\n' 'mt6989 56 0 63 90 32' ;;
    mt6989:balanced) printf '%s\n' 'mt6989 65 0 74 100 39' ;;
    mt6991:save) printf '%s\n' 'mt6991 51 0 55 76 26' ;;
    mt6991:balanced) printf '%s\n' 'mt6991 60 0 64 88 32' ;;
    mt6993:save) printf '%s\n' 'mt6993 50 0 54 70 27' ;;
    mt6993:balanced) printf '%s\n' 'mt6993 60 0 68 86 33' ;;
    mt6995:save) printf '%s\n' 'mt6995 50 0 55 65 25' ;;
    mt6995:balanced) printf '%s\n' 'mt6995 60 0 64 78 31' ;;
    o1_asic:save) printf '%s\n' 'o1_asic 57 70 91 89 32' ;;
    o1_asic:balanced) printf '%s\n' 'o1_asic 62 79 100 100 41' ;;
    sm7475:save) printf '%s\n' 'sm7475 77 0 80 93 63' ;;
    sm7475:balanced) printf '%s\n' 'sm7475 85 0 89 93 76' ;;
    sm7675:save) printf '%s\n' 'sm7675 68 0 74 84 38' ;;
    sm7675:balanced) printf '%s\n' 'sm7675 82 0 84 90 53' ;;
    sm7750:save) printf '%s\n' 'sm7750 77 0 80 86 30' ;;
    sm7750:balanced) printf '%s\n' 'sm7750 88 0 91 93 45' ;;
    sm8250:save) printf '%s\n' 'sm8250 77 0 85 94 69' ;;
    sm8250:balanced) printf '%s\n' 'sm8250 87 0 93 100 84' ;;
    sm8350:save) printf '%s\n' 'sm8350 72 0 78 89 53' ;;
    sm8350:balanced) printf '%s\n' 'sm8350 80 0 87 100 65' ;;
    sm8450:save) printf '%s\n' 'sm8450 69 0 71 88 43' ;;
    sm8450:balanced) printf '%s\n' 'sm8450 76 0 85 95 67' ;;
    sm8475:save) printf '%s\n' 'sm8475 63 0 77 78 41' ;;
    sm8475:balanced) printf '%s\n' 'sm8475 78 0 90 90 50' ;;
    sm8550:save) printf '%s\n' 'sm8550 58 0 69 77 52' ;;
    sm8550:balanced) printf '%s\n' 'sm8550 74 0 83 89 59' ;;
    sm8635:save) printf '%s\n' 'sm8635 71 0 69 79 33' ;;
    sm8635:balanced) printf '%s\n' 'sm8635 82 0 84 85 46' ;;
    sm8650:save) printf '%s\n' 'sm8650 55 61 65 77 41' ;;
    sm8650:balanced) printf '%s\n' 'sm8650 68 71 76 90 50' ;;
    sm8735:save) printf '%s\n' 'sm8735 71 61 65 81 40' ;;
    sm8735:balanced) printf '%s\n' 'sm8735 82 73 79 89 50' ;;
    sm8750:save) printf '%s\n' 'sm8750 45 0 0 57 36' ;;
    sm8750:balanced) printf '%s\n' 'sm8750 56 0 0 68 45' ;;
    sm8750_7core:save) printf '%s\n' 'sm8750_7core 46 0 0 63 36' ;;
    sm8750_7core:balanced) printf '%s\n' 'sm8750_7core 61 0 0 70 45' ;;
    sm8845:save) printf '%s\n' 'sm8845 52 0 0 57 35' ;;
    sm8845:balanced) printf '%s\n' 'sm8845 60 0 0 69 42' ;;
    sm8850:save) printf '%s\n' 'sm8850 46 0 0 55 35' ;;
    sm8850:balanced) printf '%s\n' 'sm8850 58 0 0 68 42' ;;
    sm8975:save) printf '%s\n' 'sm8975 48 0 55 58 32' ;;
    sm8975:balanced) printf '%s\n' 'sm8975 58 0 66 71 38' ;;
  esac
}

ktu_soc_profile() {
  case "$1" in
    save|balanced) _ktu_soc_mode=$1 ;;
    *) return 2 ;;
  esac

  # A non-empty ro.soc.model is authoritative.  In particular, do not let an
  # unknown explicit model fall through to SUN/CANOE/board aliases.
  _ktu_soc_raw=$(getprop ro.soc.model 2>/dev/null)
  if [ -n "$_ktu_soc_raw" ]; then
    _ktu_soc_id=$(_ktu_soc_profile_from_raw "$_ktu_soc_raw")
  else
    _ktu_soc_id=
    for _ktu_soc_prop in ro.vendor.soc.model ro.chipname ro.hardware.chipname ro.board.platform ro.vendor.qti.soc_model ro.hardware; do
      _ktu_soc_raw=$(getprop "$_ktu_soc_prop" 2>/dev/null)
      [ -n "$_ktu_soc_raw" ] || continue
      _ktu_soc_id=$(_ktu_soc_profile_from_raw "$_ktu_soc_raw")
      [ -n "$_ktu_soc_id" ] && break
    done
  fi
  case "$_ktu_soc_id" in
    ''|_unknown) _ktu_soc_id=_generic ;;
  esac

  if [ "$_ktu_soc_id" = sm8750 ]; then
    _ktu_soc_cores=$(ktu_soc_core_count 2>/dev/null)
    case "$_ktu_soc_cores" in
      7) _ktu_soc_id=sm8750_7core ;;
    esac
  fi
  _ktu_soc_profile_row "$_ktu_soc_id" "$_ktu_soc_mode"
}
