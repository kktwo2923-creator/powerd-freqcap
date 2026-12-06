#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Run in a fresh device temp directory containing ktufps and frames.jar.
set -eu
cd "$1"
backend="$2"
case "$backend" in tracefs|ebpf|auto) ;; *) exit 2;; esac
slow= fast= sampler=
cleanup() {
  for p in "$sampler" "$slow" "$fast"; do
    [ -n "$p" ] || continue
    kill -TERM "$p" 2>/dev/null || :
    wait "$p" 2>/dev/null || :
  done
}
trap cleanup EXIT
CLASSPATH="$PWD/frames.jar" /system/bin/app_process64 /system/bin HeadlessFrames 33 10000 > slow.log 2>&1 & slow=$!
CLASSPATH="$PWD/frames.jar" /system/bin/app_process64 /system/bin HeadlessFrames 8 10000 > fast.log 2>&1 & fast=$!
i=0
while [ "$i" -lt 30 ]; do
  if [ "$(head -c 6 slow.log)" = 'ready ' ] && [ "$(head -c 6 fast.log)" = 'ready ' ]; then break; fi
  sleep .10; i=$((i + 1))
done
cat slow.log fast.log
[ "$i" -lt 30 ]
./ktufps "$slow" "--$backend" --out "$PWD/run/fps" > sampler.log 2>&1 & sampler=$!
i=0
while [ "$i" -lt 55 ]; do
  sleep .10; i=$((i + 1))
  # Open the atomic state once per check to avoid reading across windows.
  cat run/fps > state.check 2>/dev/null || continue
  state= pid= tid= fps= events=
  while IFS='=' read -r key val; do
    case "$key" in state) state=$val;; pid) pid=$val;; tid) tid=$val;; fps) fps=$val;; events) events=$val;; esac
  done < state.check
  if [ "$state" = ok ] && [ "$pid" = "$slow" ] && [ -d "/proc/$slow/task/$tid" ]; then
    # Sensor target is about 30.3 Hz. The 125 Hz non-target must not dominate
    # either FPS or the number of events, and duplicate hooks must not inflate it.
    case "$fps" in 2[7-9].*|3[0-4].*) ;; *) continue;; esac
    if [ "$events" -ge 23 ] && [ "$events" -le 38 ]; then break; fi
  fi
done
cat sampler.log
cat state.check
[ "$i" -lt 55 ]
kill -TERM "$sampler"
wait "$sampler"
done_pid="$sampler"; sampler=
case "$(cat run/fps)" in *state=stopped*"fps=
"*) ;; *) exit 1;; esac
for tr in /sys/kernel/tracing /sys/kernel/debug/tracing; do
  [ -r "$tr/uprobe_events" ] || continue
  case "$(cat "$tr/uprobe_events")" in *"ktu_fps_${done_pid}_"*) exit 1;; esac
  for inst in "$tr"/instances/ktu_fps_"${done_pid}"_*; do
    if [ -e "$inst" ]; then exit 1; fi
  done
done
printf 'PASS device: %s, target PID %d, foreign producer %d, clean stop\n' "$backend" "$slow" "$fast"
