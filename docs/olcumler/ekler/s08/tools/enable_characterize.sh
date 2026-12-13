#!/usr/bin/env bash
# S08 spike: characterize "time from DP-5 enable to first live vblank" under 3 variants.
#   A = plain enable (Mutter configures), no extra traffic
#   B = A + DRM connector polling every 50 ms (emulates maya-hostd resolve() during settle)
#   C = A + TearFree on right after the CRTC appears (as maya-hostd does)
# Safety: >= 12 s cooldown between cycles; aborts if gnome-shell logs logical-monitor assertions.
# Usage: enable_characterize.sh <tools_bin_dir> <out_dir> [rounds]
set -u
BIN=$1; OUT=$2; ROUNDS=${3:-3}
ST=/sys/class/drm/card2-DP-5/status
mkdir -p "$OUT"
ms() { date +%s%3N; }
crtc_of() { xrandr --current | awk '/^DisplayPort-4 /{print ($3 ~ /^[0-9]+x/) ? "on" : "off"; exit}'; }
assert_count() { journalctl --user -b --no-pager 2>/dev/null | grep -c "logical_monitor" ; }
[ "$(cat $ST)" = disconnected ] || { echo "DP-5 not off at start; abort"; exit 1; }
A0=$(assert_count)
echo "variant,round,crtc_ms,first_live_ms,dpms,enabled" > "$OUT/summary.csv"
for r in $(seq "$ROUNDS"); do
  for v in A B C; do
    log="$OUT/vbl_${v}${r}.log"
    "$BIN/vbl_probe" /dev/dri/card2 1 60 100 > "$log" 2>&1 &
    VP=$!
    PP=""
    T0=$(ms)
    echo on > "$ST"
    [ "$v" = B ] && { "$BIN/drm_poll" /dev/dri/card2 50 9 & PP=$!; }
    crtc_ms=-1
    for _ in $(seq 60); do
      if [ "$(crtc_of)" = on ]; then crtc_ms=$(( $(ms)-T0 )); break; fi
      sleep 0.05
    done
    if [ "$crtc_ms" = -1 ]; then
      xrandr --output DisplayPort-4 --auto --right-of eDP; crtc_ms="fallback"
    fi
    [ "$v" = C ] && xrandr --output DisplayPort-4 --set TearFree on
    sleep 1
    dpms=$(cat /sys/class/drm/card2-DP-5/dpms); en=$(cat /sys/class/drm/card2-DP-5/enabled)
    sleep 8
    kill "$VP" 2>/dev/null; wait "$VP" 2>/dev/null
    [ -n "$PP" ] && { kill "$PP" 2>/dev/null; wait "$PP" 2>/dev/null; }
    # first successful wait relative to enable (probe starts ~0 ms before T0)
    first=$(awk '$3=="rc=0"{print $1; exit}' "$log")
    echo "$v,$r,$crtc_ms,${first:--1},$dpms,$en" | tee -a "$OUT/summary.csv"
    xrandr --output DisplayPort-4 --off
    sleep 1
    echo off > "$ST"
    if [ "$(assert_count)" != "$A0" ]; then echo "gnome-shell logical_monitor assertion detected; abort"; exit 2; fi
    sleep 12
  done
done
echo "finished"
