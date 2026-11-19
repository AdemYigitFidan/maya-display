#!/usr/bin/env bash
# S02 spike: virtual output control. usage: vout.sh on <mode> | off | tearfree <on|off|auto> | status
set -u
OUT=DisplayPort-4
CONN=DP-5
card=""
for c in /sys/class/drm/card[0-9]*; do
  [[ "$c" == *-* ]] && continue
  if [ "$(cat "$c/device/vendor" 2>/dev/null)" = "0x1002" ]; then card=$(basename "$c"); break; fi
done
[ -n "$card" ] || { echo "no AMD card found" >&2; exit 1; }
st=/sys/class/drm/$card-$CONN/status
show() { xrandr --query | grep "$OUT"; echo "status: $(cat "$st" 2>/dev/null)"; }
case "${1:-}" in
  on)
    mode=${2:?usage: vout.sh on <mode>}
    echo on > "$st" || exit 1
    sleep 2
    xrandr --output $OUT --mode "$mode" --rate 60 --right-of eDP || exit 1
    show ;;
  off)
    xrandr --output $OUT --off
    echo off > "$st"
    show ;;
  tearfree)
    case "${2:-}" in on|off|auto) ;; *) echo "usage: vout.sh tearfree <on|off|auto>" >&2; exit 1 ;; esac
    xrandr --output $OUT --set TearFree "$2" || exit 1
    show ;;
  status) show ;;
  *) echo "usage: vout.sh on <mode> | off | tearfree <on|off|auto> | status" >&2; exit 1 ;;
esac
