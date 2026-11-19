#!/usr/bin/env bash
# G3 matrix: TearFree {auto,off,on} x content {static,scroll,video}, 10 s each. Output -> logs/g3-*.log
cd "$(dirname "$0")/../.."
S=spikes/S02-common; P=spikes/S02-fbprobe/build/fbprobe; L=spikes/S02-fbprobe/logs
for tf in auto off on; do
  xrandr --output DisplayPort-4 --set TearFree $tf; sleep 2
  for c in static scroll video; do
    $S/activity.sh $c 13 1920 >/dev/null 2>&1 & A=$!
    sleep 2
    $P DP-5 10 --csv $L/g3-$tf-$c.csv > $L/g3-$tf-$c.log 2>&1
    wait $A
    echo "== TearFree=$tf content=$c"; grep -E 'new fb|AMD:|plane src|vblanks=|mean_vblank|p50|outside|histogram' $L/g3-$tf-$c.log | sort -u | head -12
  done
done
xrandr --output DisplayPort-4 --set TearFree on
