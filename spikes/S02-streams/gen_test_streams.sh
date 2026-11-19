#!/usr/bin/env bash
# Generates the S03 decoder test streams into docs/olcumler/test-akislari/ (gitignored, README is committed).
# Needs: virtual output DisplayPort-4 enabled at 2944x1840 with TearFree on, setcap'd ffmpeg-kms (S02 setup).
set -eu
cd "$(dirname "$0")/../.."
F=spikes/S02-setup/build/ffmpeg-kms; D=docs/olcumler/test-akislari; mkdir -p "$D"
RD=$(for r in /sys/class/drm/renderD*; do [[ "$(cat $r/device/vendor)" == 0x1002 ]] && echo /dev/dri/$(basename $r); done)
CARD=$(for c in /sys/class/drm/card[0-9]*; do [[ "$(basename $c)" == *-* ]] && continue; [[ "$(cat $c/device/vendor)" == 0x1002 ]] && echo /dev/dri/$(basename $c); done)
CRTC=$(spikes/S02-fbprobe/build/fbprobe DP-5 1 2>/dev/null | sed -nE 's/.*crtc_id=([0-9]+).*/\1/p' | head -1)
KMS="-device $CARD -f kmsgrab -crtc_id $CRTC -framerate 60 -i -"
HW="-vf hwmap=derive_device=vaapi,scale_vaapi=format=nv12:out_color_matrix=bt709:out_range=tv"
COL="-color_primaries bt709 -color_trc bt709 -colorspace bt709 -color_range tv"
q() { ffmpeg -hide_banner -v error -y "$@"; }

echo "== 1. desktop scroll, native 2944x1840, real VCN output (10 s each)"
for codec in hevc av1 h264; do
  case $codec in
    hevc) ENC="-c:v hevc_vaapi -bf 0 -g 100000 -rc_mode CQP -qp 26"; EXT=hevc ;;
    av1)  ENC="-c:v av1_vaapi -bf 0 -g 100000 -rc_mode CQP -qp 128"; EXT=ivf ;;
    h264) ENC="-c:v h264_vaapi -bf 0 -g 100000 -rc_mode CQP -qp 24 -profile:v high -level 52"; EXT=h264 ;;
  esac
  spikes/S02-common/activity.sh scroll 14 1920 >/dev/null 2>&1 & A=$!; sleep 2
  $F -hide_banner -v error -y $KMS $HW $ENC -async_depth 1 $COL -t 10 "$D/desktop_2944x1840.$EXT"
  wait $A; echo "  $D/desktop_2944x1840.$EXT"
done

echo "== 2. scaled modes from the native HEVC recording, software low-delay encoders"
for m in 2208x1380 1960x1224 1472x920; do
  SC="-vf scale=${m/x/:}:flags=lanczos,format=yuv420p"
  q -i "$D/desktop_2944x1840.hevc" $SC -c:v libx265 -preset fast -x265-params "bframes=0:ref=1:keyint=-1:rc-lookahead=0:repeat-headers=1:log-level=error" -qp 26 $COL "$D/desktop_$m.hevc"
  q -i "$D/desktop_2944x1840.hevc" $SC -c:v libsvtav1 -preset 10 -svtav1-params "pred-struct=1:keyint=-1:lookahead=0" -crf 30 $COL "$D/desktop_$m.ivf"
  q -i "$D/desktop_2944x1840.hevc" $SC -c:v libx264 -preset fast -tune zerolatency -bf 0 -refs 1 -g 100000 -qp 24 -level 52 $COL "$D/desktop_$m.h264"
  echo "  $D/desktop_$m.{hevc,ivf,h264}"
done

echo "== 3. colour range pattern 2944x1840 (bars Y=16,235,0,255; Cb=Cr=128), lossless HEVC"
PAT="nullsrc=s=2944x1840:r=60,format=yuv420p,geq=lum='if(lt(X,736),16,if(lt(X,1472),235,if(lt(X,2208),0,255)))':cb=128:cr=128"
q -f lavfi -i "$PAT" -t 2 -c:v libx265 -x265-params "lossless=1:bframes=0:log-level=error" -color_range tv  -colorspace bt709 -color_primaries bt709 -color_trc bt709 "$D/color_bars_limited_tag.hevc"
q -f lavfi -i "$PAT" -t 2 -c:v libx265 -x265-params "lossless=1:bframes=0:log-level=error" -color_range pc  -colorspace bt709 -color_primaries bt709 -color_trc bt709 "$D/color_bars_full_tag.hevc"

echo "== 4. crop/edge pattern per mode: black, 2 px red outer ring, 2 px green inner ring, lossless HEVC"
for m in 2944x1840 2208x1380 1960x1224 1472x920; do
  q -f lavfi -i "color=c=black:s=$m:r=60,drawbox=x=0:y=0:w=iw:h=ih:color=red:t=2,drawbox=x=2:y=2:w=iw-4:h=ih-4:color=lime:t=2,format=yuv420p" -t 2 \
    -c:v libx265 -x265-params "lossless=1:bframes=0:log-level=error" $COL "$D/crop_$m.hevc"
done

echo "== 5. inventory"
for f in "$D"/*.{hevc,ivf,h264}; do
  printf "%-48s %s\n" "$(basename $f)" "$(ffprobe -v error -select_streams v:0 -count_packets -show_entries stream=codec_name,width,height,nb_read_packets,color_range -of csv=p=0 "$f")"
done
