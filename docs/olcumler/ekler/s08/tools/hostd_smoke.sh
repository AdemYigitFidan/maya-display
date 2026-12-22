#!/usr/bin/env bash
# S08 smoke: real maya-hostd (--no-adb) + maya-testrecv; scroll activity on the virtual output.
# Usage: hostd_smoke.sh <hostd.conf> <out_dir> [seconds]
set -u
H=/home/vertex/dev/project/maya_mirror/host
CONF=$1; OUT=$2; SECS=${3:-10}
mkdir -p "$OUT"
ms() { date +%s%3N; }
T0=$(ms)
"$H/build/relwithdebinfo/maya-hostd" --foreground --no-adb --log-level debug --config "$CONF" > "$OUT/hostd.log" 2>&1 &
HP=$!
sleep 0.3
"$H/build/relwithdebinfo/tools/maya-testrecv" --out /dev/null --video-port 29183 --control-port 29184 \
  --lat-csv "$OUT/lat.csv" > "$OUT/recv.log" 2>&1 &
RP=$!
for _ in $(seq 300); do
  grep -q "streaming" "$OUT/hostd.log" && break
  kill -0 "$HP" 2>/dev/null || break
  sleep 0.05
done
echo "$(( $(ms)-T0 )) ms: hostd streaming"
"$H/scripts/gen_activity.sh" scroll >/dev/null
sleep "$SECS"
"$H/scripts/gen_activity.sh" stop >/dev/null
sleep 1
kill -TERM "$HP" 2>/dev/null; wait "$HP"; echo "hostd rc=$?"
wait "$RP"; echo "recv rc=$?"
grep -E "Mutter|vblank live|streaming|summary|health loop|ERROR|WARN" "$OUT/hostd.log" | cut -c12-260
tail -1 "$OUT/recv.log"
