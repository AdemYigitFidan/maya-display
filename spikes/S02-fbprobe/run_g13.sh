#!/usr/bin/env bash
# G13: content cadence on DP-5 for a 60 fps video while eDP runs at 144 vs 60 Hz.
# Captures DP-5 with kmsgrab (QP 16), then counts duplicated / skipped content frames.
cd "$(dirname "$0")/../.."
OUT=${OUT:-/tmp}; F=spikes/S02-setup/build/ffmpeg-kms; L=spikes/S02-fbprobe/logs
for rate in 144 60; do
  xrandr --output eDP --mode 1920x1080 --rate $rate; sleep 3
  spikes/S02-common/activity.sh video 22 1920 >/dev/null 2>&1 & A=$!; sleep 4
  $F -hide_banner -v error -y -device /dev/dri/card2 -f kmsgrab -crtc_id 368 -framerate 60 -i - \
     -vf 'hwmap=derive_device=vaapi,scale_vaapi=format=nv12' -c:v hevc_vaapi -bf 0 -g 100000 -rc_mode CQP -qp 16 -async_depth 1 -t 15 $OUT/g13-edp$rate.hevc
  wait $A
  ./spikes/S02-fbprobe/build/fbprobe DP-5 1 >/dev/null 2>&1
  python3 - "$OUT/g13-edp$rate.hevc" "$rate" <<'PY'
import subprocess,sys
W,H=368,230
raw=subprocess.run(["ffmpeg","-v","error","-i",sys.argv[1],"-vf",f"crop=1920:1200:0:0,scale={W}:{H},format=gray","-f","rawvideo","-"],capture_output=True).stdout
n=len(raw)//(W*H); fr=[raw[i*W*H:(i+1)*W*H] for i in range(n)]
d=[sum(abs(a-b) for a,b in zip(fr[i][::7],fr[i-1][::7])) for i in range(1,n)]
dup=sum(1 for x in d if x==0)
runs=[];c=0
for x in d:
    if x==0: c+=1
    else:
        if c: runs.append(c)
        c=0
print(f"eDP {sys.argv[2]} Hz: frames={n} duplicate={dup} ({100*dup/max(1,len(d)):.2f}%) dup-runs={sorted(set(runs))} longest={max(runs) if runs else 0}")
PY
done
xrandr --output eDP --mode 1920x1080 --rate 144
xrandr --query | grep -A1 '^eDP' | tail -1
