#!/usr/bin/env bash
# S02 spike: generate screen activity. usage: activity.sh <static|scroll|type|video> <seconds> [x_offset]
set -u
mode=${1:-}; secs=${2:-}; xoff=${3:-}
[[ "$mode" =~ ^(static|scroll|type|video)$ && "$secs" =~ ^[0-9]+$ ]] || { echo "usage: $0 <static|scroll|type|video> <seconds> [x_offset]" >&2; exit 1; }
if [ -z "$xoff" ]; then
  xoff=$(xrandr --query | sed -n 's/^eDP[^ ]* connected \(primary \)\?\([0-9]*\)x[0-9]*+.*/\2/p' | head -1)
  [ -n "$xoff" ] || { echo "cannot parse eDP width from xrandr" >&2; exit 1; }
fi
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; wait 2>/dev/null; }
trap cleanup EXIT INT TERM
case "$mode" in
  static) ;;
  scroll) xterm -geometry 230x70+$xoff+0 -e 'yes | nl' & pids+=($!) ;;
  type)
    command -v xdotool >/dev/null || { echo "xdotool not installed (sudo apt install xdotool)" >&2; exit 1; }
    xterm -geometry 230x70+$xoff+0 -e 'cat > /dev/null' & pids+=($!)
    sleep 1
    (
      end=$((SECONDS + secs))
      while [ $SECONDS -lt $end ]; do
        xdotool type --delay 30 'The quick brown fox jumps over the lazy dog 0123456789. ' 2>/dev/null
      done
    ) & pids+=($!)
    ;;
  video) ffplay -left "$xoff" -top 0 -x 2944 -y 1840 -f lavfi testsrc2=s=1920x1200:r=60 -loglevel quiet & pids+=($!) ;;
esac
sleep "$secs"
