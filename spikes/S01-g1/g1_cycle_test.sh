#!/usr/bin/env bash
# S01 / G1 — second run: on/off cycles using status=off (detect keeps the emulated sink),
# new EDID (manufacturer MMR), vblank per cycle and at 1472x920.
# Run in YOUR OWN terminal inside the X11 session:
#   bash spikes/S01-g1/g1_cycle_test.sh [DP-N]     (default DP-5)
set -u
CONNECTOR="${1:-DP-5}"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
EDID_SRC="$REPO/host/tools/edid/maya-ideatabpro.bin"
EDID_FW="/lib/firmware/edid/maya-ideatabpro.bin"
PROBE="$REPO/spikes/S01-vblank/build/vblank_probe"
LOGDIR="$REPO/spikes/S01-g1/logs"; mkdir -p "$LOGDIR"
LOG="$LOGDIR/g1-cycles-$(date +%Y%m%d-%H%M%S)-$CONNECTOR.log"
exec > >(tee -a "$LOG") 2>&1
step() { echo; echo "=================== $* ==================="; }

CARD=""
for c in /sys/class/drm/card[0-9]*; do
  [[ "$(basename "$c")" == *-* ]] && continue
  [[ "$(cat "$c/device/vendor" 2>/dev/null)" == "0x1002" ]] && CARD="$(basename "$c")"
done
STATUS="/sys/class/drm/$CARD-$CONNECTOR/status"; MODES="/sys/class/drm/$CARD-$CONNECTOR/modes"
XOUT=""

cleanup() {
  step "CLEANUP"
  [[ -n "$XOUT" ]] && xrandr --output "$XOUT" --off
  echo off | sudo tee "$STATUS" >/dev/null; sleep 2
  echo "final status: $(cat "$STATUS")"; xrandr --query | grep -E '^DisplayPort'; xrandr --listmonitors
  echo; echo "LOG: $LOG"
}
trap cleanup EXIT

step "0. PREFLIGHT"
date -Is; echo "card=$CARD connector=$CONNECTOR"
sudo -v || exit 1
echo "status before: $(cat "$STATUS")"

step "1. reinstall EDID (manufacturer MMR) + param"
sudo install -D -m644 "$EDID_SRC" "$EDID_FW" && cmp "$EDID_SRC" "$EDID_FW" && echo "[OK] firmware updated"
echo "$CONNECTOR:edid/maya-ideatabpro.bin" | sudo tee /sys/module/drm/parameters/edid_firmware >/dev/null
echo "edid_firmware: '$(cat /sys/module/drm/parameters/edid_firmware)'"
echo off | sudo tee "$STATUS" >/dev/null; sleep 2
echo "status after reset(off): $(cat "$STATUS")"

for i in 1 2 3 4 5; do
  step "CYCLE $i"
  echo on | sudo tee "$STATUS" >/dev/null; sleep 3
  S_ON="$(cat "$STATUS")"; M_ON="$(sort -u "$MODES" | wc -l)"
  XOUT="$(xrandr --query | awk '/^DisplayPort-[0-9]+ connected/{print $1}' | head -1)"
  xrandr --output "$XOUT" --mode 2944x1840 --rate 60 --right-of eDP; sleep 3
  MON_ON="$(xrandr --listmonitors | grep -c "$XOUT")"
  MANU="$(xrandr --verbose | awk -v o="$XOUT" '$1==o{f=1} f&&/EDID:/{e=1;next} e&&/^\t\t[0-9a-f]+$/{gsub(/[ \t]/,"");printf "%s",$0;next} e{exit}' | xxd -r -p | edid-decode 2>/dev/null | awk '/Manufacturer:/{print $2; exit}')"
  VB="$(sudo "$PROBE" "$CONNECTOR" 120 | awk '/mean_ms|std_ms|missed/{printf "%s ", $0}')"
  xrandr --output "$XOUT" --off
  echo off | sudo tee "$STATUS" >/dev/null; sleep 3
  S_OFF="$(cat "$STATUS")"
  X_OFF="$(xrandr --query | grep -c "^$XOUT connected")"
  MON_OFF="$(xrandr --listmonitors | head -1)"
  echo "cycle $i: ON[status=$S_ON uniq_modes=$M_ON xout=$XOUT monitor=$MON_ON manufacturer=$MANU vblank: $VB] OFF[status=$S_OFF xrandr_connected=$X_OFF $MON_OFF]"
done

step "6. vblank at 1472x920 (600 frames)"
echo on | sudo tee "$STATUS" >/dev/null; sleep 3
XOUT="$(xrandr --query | awk '/^DisplayPort-[0-9]+ connected/{print $1}' | head -1)"
xrandr --output "$XOUT" --mode 1472x920 --right-of eDP; sleep 3
xrandr --query | grep -A1 "^$XOUT"
sudo "$PROBE" "$CONNECTOR" 600

step "7. vblank at 2944x1840 (600 frames)"
xrandr --output "$XOUT" --mode 2944x1840 --rate 60 --right-of eDP; sleep 3
sudo "$PROBE" "$CONNECTOR" 600
read -r -p ">>> GNOME Ayarlar > Ekranlar'daki 2. ekranın adı şimdi ne görünüyor? (yaz ve Enter): " NAME
echo "USER: GNOME display name = $NAME"
step "DONE"
