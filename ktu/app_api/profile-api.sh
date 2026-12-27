# Materialise just the selected rows as data, never source configuration.
# Fresh / explicit apply: select a new global profile, independent application
# templates and 100% category sliders. Existing enable flags are never changed.
# Migrate once: old sliders scaled GLOBAL CPU. Do not reuse them as multipliers
# of an already-reduced app row. Keep old values in the full .prev backup;
# leave screen-off, global non-defaults, application lists and EM mode alone.
ktu_write_profile() {
  local mode="$1" how="$2" profile app_rows save tmp id
  case "$mode" in save|balanced) ;; *) err '档位应为 save 或 balanced' ;; esac
  [ -f "$CONF" ] && [ ! -L "$CONF" ] || err '缺少普通配置文件'
  cfg_lock
  if [ "$how" = migrate ] && grep -q '^[[:space:]]*KTU_PROFILE=' "$CONF"; then
    # Never reset custom rows or percentages on a profile upgrade.
    local missing='' k
    for k in $SCENE_CAP_KEYS; do
      grep -q "^[[:space:]]*$k[[:space:]]*=" "$CONF" || missing="$missing $k"
    done
    if [ -n "$missing" ]; then
      tmp=$(mktemp "$MODDIR/.profile.XXXXXX") || err '无法创建配置临时文件'
      if ! awk -v keys="$missing" '{ print } END {
          n=split(keys,a," "); for(i=1;i<=n;i++) print a[i] "=0,0,0,0,0"
        }' "$CONF" > "$tmp" || ! chmod 0644 "$tmp" || ! mv -f "$tmp" "$CONF"; then
        rm -f "$tmp"; err '补齐场景配置失败'
      fi
    fi
    cfg_unlock; echo kept; return 0
  fi
  profile=$(ktu_soc_profile "$mode") || err '芯片预设匹配失败'
  set -- $profile
  [ "$#" = 6 ] || err '芯片预设无效'
  id=$1
  app_rows=$(ktu_app_rows "$id") || err '芯片分类表不完整'
  save=$(_ktu_soc_profile_row "$id" save) || err '芯片省电档不完整'
  tmp=$(mktemp "$MODDIR/.profile.XXXXXX") || err '无法创建配置临时文件'
  set -- /sys/devices/system/cpu/cpufreq/policy[0-9]*
  if ! awk -v clusters="$#" -v profile="$profile" -v save="$save" -v cats="$app_rows" -v how="$how" -v mode="$mode" '
    function vector(row,  v, n,i) {
      n=split(row,v," "); if(n!=6) return ""
      if(!v[4]) v[4]=int((v[2]+v[5])/2)
      if(!v[3]) v[3]=int((v[2]+v[4])/2)
      for(i=2;i<=6;i++) if(v[i]<1 || v[i]>100) return ""
      return v[2] "," v[3] "," v[4] "," v[5] "," v[6]
    }
    BEGIN {
      base=vector(profile); eco=vector(save)
      if(base=="" || eco=="" || split(cats,app," ")!=3) { bad=1; exit 1 }
      split(profile,chip," "); split(base,g,",")
      split("CPU_PCT_BIG CPU_PCT_MID2 CPU_PCT_MID CPU_PCT_LITTLE GPU_PCT",keys," ")
      split("44 50 48 60 70",stock," ")
      split("MEDIA SOCIAL READING MUSIC NAV CAMERA",sc," ")
      app[4]=app[3]; app[5]=eco; app[6]=base
      for(i=1;i<=5;i++) { newval[keys[i]]=g[i]; legacy[keys[i]]=stock[i] }
      for(i=1;i<=6;i++) {
        k="SCENE_" sc[i] "_PCT"; newval[k]=100
      }
    }
    {
      k=$0; sub(/=.*/,"",k); gsub(/^[ \t]+|[ \t]+$/,"",k)
      if(index($0,"=") && k ~ /^SCENE_(STATIC|MEDIA|SOCIAL|READING|MUSIC|NAV|CAMERA)_CAP$/) seen[k]=1
      if(index($0,"=") && (k in newval)) {
        v=substr($0,index($0,"=")+1); sub(/#.*/,"",v); gsub(/^[ \t]+|[ \t\r]+$/,"",v)
        old[k]=v; next
      }
      if(k=="KTU_PROFILE" || k=="KTU_SOC_LAYOUT" || k ~ /^APP_CAP_(MEDIA|SOCIAL|READING|MUSIC|NAV|CAMERA)$/) next
      print
    }
    END {
      if(bad) exit 1
      print "KTU_PROFILE=" chip[1] ":" mode
      # Legacy three-cluster installs addressed the middle cluster as MID2.
      # Do not silently discard a manual MID2 on those devices.
      if(how=="migrate" && clusters==3 && ("CPU_PCT_MID2" in old) && old["CPU_PCT_MID2"]!=50 &&
         (!("CPU_PCT_MID" in old) || old["CPU_PCT_MID"]==48)) newval["CPU_PCT_MID"]=old["CPU_PCT_MID2"]
      print "KTU_SOC_LAYOUT=1"
      for(i=1;i<=11;i++) {
        k=(i<=5?keys[i]:"SCENE_" sc[i-5] "_PCT")
        if(how=="migrate" && i<=5 && (k in old) && old[k]!=legacy[k]) newval[k]=old[k]
        print k "=" newval[k]
      }
      for(i=1;i<=6;i++) print "APP_CAP_" sc[i] "=" app[i]
      # Delegate topology and OPP discovery to the daemon. Zero columns
      # keep the existing live percentages instead of freezing a guessed OPP.
      sc[7]="STATIC"
      for(i=1;i<=7;i++) {
        k="SCENE_" sc[i] "_CAP"
        if(!(k in seen)) print k "=0,0,0,0,0"
      }
    }' "$CONF" > "$tmp" || ! chmod 0644 "$tmp" ||
      ! cp -f "$CONF" "$MODDIR/powerd.conf.prev" || ! mv -f "$tmp" "$CONF"; then
    rm -f "$tmp"; cfg_unlock; err '写入芯片配置失败'
  fi
  cfg_unlock
  echo "$id:$mode"
}
