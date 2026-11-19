#!/usr/bin/env bash
# G5: vaenc timing in all 4 modes (scroll content), samples GPU clocks mid-run.
cd "$(dirname "$0")/../.."
OUT=${OUT:-/tmp}; D=$(for c in /sys/class/drm/card[0-9]*; do [[ "$(basename $c)" == *-* ]] && continue; [[ "$(cat $c/device/vendor)" == 0x1002 ]] && echo $c/device; done)
EXTRA="${EXTRA:-}"; TAG="${TAG:-default}"
for m in 2944x1840 2208x1380 1960x1224 1472x920; do
  xrandr --output DisplayPort-4 --mode $m --rate 60 --right-of eDP; sleep 3
  spikes/S02-common/activity.sh scroll 14 1920 >/dev/null 2>&1 & B=$!; sleep 2
  ( sleep 2; grep '\*' $D/pp_dpm_vclk $D/pp_dpm_sclk | sed 's#.*/pp_dpm_##' | tr '\n' ' ' > $OUT/clk-$TAG-$m.txt ) &
  ./spikes/S02-vaenc/build/vaenc DP-5 --frames 300 --qp 26 $EXTRA --out $OUT/g5-$TAG-$m.hevc --csv spikes/S02-vaenc/logs/g5-$TAG-$m.csv > spikes/S02-vaenc/logs/g5-$TAG-$m.log 2>&1
  wait $B 2>/dev/null; sleep 0.5
  printf "%-10s " $m; grep -E 'encoder:|t_total|P-frame bytes' spikes/S02-vaenc/logs/g5-$TAG-$m.log | sed -E 's/encoder: display ([0-9x]+) coded ([0-9x]+).*/disp=\1 coded=\2/' | tr -s ' ' | tr '\n' ' '; echo " clk: $(cat $OUT/clk-$TAG-$m.txt)"
done
xrandr --output DisplayPort-4 --mode 2944x1840 --rate 60 --right-of eDP
