#!/usr/bin/env bash
# usage: run_probe.sh caps | push | decode-one <file> <mime> <cfg> [decoder] | decode-matrix | show <file> [hold_s] [decoder] | modes [file] [decoder]
set -u
ADB=$HOME/Android/Sdk/platform-tools/adb
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
PKG=dev.mayamirror.probe
RDIR=/sdcard/Android/data/$PKG/files
OUT=$HERE/results
mkdir -p "$OUT"

# run <cmd> <timeout_s> <am extras...> ; waits for "DONE <cmd>" in logcat
run() {
  local cmd=$1 to=$2; shift 2
  $ADB shell input keyevent KEYCODE_WAKEUP; $ADB shell wm dismiss-keyguard 2>/dev/null
  $ADB logcat -c
  $ADB shell am start -S -W -n $PKG/.ProbeActivity --es cmd "$cmd" "$@" >/dev/null || { echo "am start failed" >&2; return 1; }
  local i=0
  while ! $ADB logcat -d -s MAYAPROBE:I | grep -q "DONE $cmd\$"; do
    sleep 0.5; i=$((i+1))
    if [ $i -gt $((to*2)) ]; then echo "TIMEOUT waiting for DONE $cmd" >&2; $ADB logcat -d -s MAYAPROBE | tail -5 >&2; return 2; fi
  done
  $ADB logcat -d -s MAYAPROBE:I | grep -E "SUMMARY|FAIL" | tail -2
}

tagof() { case "$1" in *lowlatency*) echo ll;; *) echo plain;; esac; }

pull() { $ADB pull "$RDIR/$1" "$OUT/$1" >/dev/null; }

decode_one() { # file mime cfg [decoder]
  local f=$1 mime=$2 cfg=$3 dec=${4:-}
  local tag; tag=$(tagof "$dec")
  local rf="decode_${f}_c${cfg}_${tag}.json"
  $ADB shell rm -f "$RDIR/$rf" "$RDIR/error_decode.json"
  local extra=(--es file "$f" --es mime "$mime" --ei cfg "$cfg")
  [ -n "$dec" ] && extra+=(--es decoder "$dec")
  run decode 60 "${extra[@]}" || true
  pull "$rf" || { pull error_decode.json; echo "no result for $rf" >&2; return 1; }
  echo "$OUT/$rf"
}

table() {
  python3 -I - "$OUT" <<'PY'
import json,glob,os,sys,re
rows=[]
for p in sorted(glob.glob(os.path.join(sys.argv[1],'decode_desktop_*.json'))):
    r=json.load(open(p))
    m=re.search(r'(\d+x\d+)',r['file']).group(1)
    ext=r['file'].rsplit('.',1)[1]
    rows.append((m,ext,r['cfg'],r['decoder'],r['decode_us']['p50']/1000,r['decode_us']['p95']/1000,r['held_before_first_output'],r['out_fps'],len(r['errors']),r['frames_out']))
rows.sort(key=lambda x:(-int(x[0].split('x')[0]),x[1],x[3],x[2]))
print(f"{'mode':10} {'codec':5} {'cfg':3} {'decoder':32} {'p50ms':>7} {'p95ms':>7} {'held':>4} {'fps':>6} {'err':>3} {'out':>4}")
for r in rows:
    print(f"{r[0]:10} {r[1]:5} {r[2]:<3} {r[3]:32} {r[4]:7.2f} {r[5]:7.2f} {r[6]:4} {r[7]:6.1f} {r[8]:3} {r[9]:4}")
PY
}

case "${1:-}" in
  caps)
    $ADB shell rm -f "$RDIR/caps.json" 2>/dev/null
    run caps 60 && pull caps.json && echo "$OUT/caps.json" ;;
  push)
    $ADB shell "mkdir -p $RDIR" 2>/dev/null
    for f in "$REPO"/docs/olcumler/test-akislari/*.{hevc,ivf,h264}; do
      [ -f "$f" ] && $ADB push "$f" "$RDIR/" >/dev/null && echo "pushed $(basename "$f")"
    done ;;
  decode-one)
    shift; decode_one "$@" ;;
  decode-matrix)
    for m in 2944x1840 2208x1380 1960x1224 1472x920; do
      for pair in hevc:video/hevc ivf:video/av01 h264:video/avc; do
        ext=${pair%%:*}; mime=${pair#*:}
        case $ext in hevc) cod=hevc;; ivf) cod=av1;; h264) cod=avc;; esac
        f=desktop_$m.$ext
        LL=c2.mtk.$cod.decoder.lowlatency
        for cfg in 0 1 2; do decode_one "$f" "$mime" $cfg || true; done
        for cfg in 0 2; do decode_one "$f" "$mime" $cfg "$LL" || true; done
      done
    done
    table ;;
  table) table ;;
  show)
    f=$2; hold=${3:-8}; dec=${4:-}
    extra=(--es file "$f" --ei hold_s "$hold"); [ -n "$dec" ] && extra+=(--es decoder "$dec")
    run show $((hold+60)) "${extra[@]}" && pull "show_$f.json" ;;
  modes)
    f=${2:-}; dec=${3:-}
    extra=(); [ -n "$f" ] && extra+=(--es file "$f"); [ -n "$dec" ] && extra+=(--es decoder "$dec")
    run modes 120 "${extra[@]}" && pull modes.json && echo "$OUT/modes.json" ;;
  *) sed -n 2p "$0"; exit 1 ;;
esac
