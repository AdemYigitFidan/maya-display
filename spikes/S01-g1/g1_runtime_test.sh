#!/usr/bin/env bash
# S01 / G1 — Yol A (runtime, no reboot) virtual-monitor feasibility test.
# Run in YOUR OWN terminal inside the X11 session (sudo will ask for the password):
#   bash spikes/S01-g1/g1_runtime_test.sh [DP-N]     (default DP-5)
# Every step is logged to spikes/S01-g1/logs/g1-<timestamp>.log
# On exit (success, failure or Ctrl+C) the virtual output is turned OFF again.
set -u

CONNECTOR="${1:-DP-5}"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
EDID_SRC="$REPO/host/tools/edid/maya-ideatabpro.bin"
EDID_FW="/lib/firmware/edid/maya-ideatabpro.bin"
PROBE="$REPO/spikes/S01-vblank/build/vblank_probe"
LOGDIR="$REPO/spikes/S01-g1/logs"
mkdir -p "$LOGDIR"
LOG="$LOGDIR/g1-$(date +%Y%m%d-%H%M%S)-$CONNECTOR.log"
exec > >(tee -a "$LOG") 2>&1

step() { echo; echo "=================== $* ==================="; }
ok()   { echo "[OK]   $*"; }
bad()  { echo "[FAIL] $*"; }

# --- locate AMD card (never hard-code card numbers) ---
CARD=""
for c in /sys/class/drm/card[0-9]*; do
  [[ "$(basename "$c")" == *-* ]] && continue
  [[ "$(cat "$c/device/vendor" 2>/dev/null)" == "0x1002" ]] && CARD="$(basename "$c")"
done
STATUS="/sys/class/drm/$CARD-$CONNECTOR/status"
MODES="/sys/class/drm/$CARD-$CONNECTOR/modes"
XOUT=""

cleanup() {
  step "CLEANUP (virtual output -> off)"
  [[ -n "$XOUT" ]] && xrandr --output "$XOUT" --off && echo "xrandr --output $XOUT --off"
  echo detect | sudo tee "$STATUS" >/dev/null && echo "status <- detect"
  sleep 2
  echo "status now: $(cat "$STATUS")"
  xrandr --listmonitors
  echo; echo "LOG: $LOG"
}
trap cleanup EXIT

step "0. PREFLIGHT"
echo "date: $(date -Is)"; uname -r
echo "AMD card: $CARD   connector: $CONNECTOR   status file: $STATUS"
[[ -z "$CARD" || ! -e "$STATUS" ]] && { bad "AMD card / connector not found"; exit 2; }
echo "status: $(cat "$STATUS")"
echo "edid_firmware (before): '$(cat /sys/module/drm/parameters/edid_firmware)'"
[[ -f "$EDID_SRC" ]] || { bad "missing $EDID_SRC"; exit 2; }
[[ -x "$PROBE" ]] || { bad "missing $PROBE (build it first, see spikes/S01-vblank/README.md)"; exit 2; }
xrandr --query | grep -E 'connected'

step "1. install EDID firmware -> $EDID_FW"
sudo install -D -m644 "$EDID_SRC" "$EDID_FW" && ok "installed" || { bad "install"; exit 1; }
cmp "$EDID_SRC" "$EDID_FW" && ok "identical"

step "2. drm.edid_firmware <- $CONNECTOR:edid/maya-ideatabpro.bin"
echo "$CONNECTOR:edid/maya-ideatabpro.bin" | sudo tee /sys/module/drm/parameters/edid_firmware >/dev/null
echo "edid_firmware (after): '$(cat /sys/module/drm/parameters/edid_firmware)'"

step "3. force connector: status <- on"
BEFORE_CONNECTED="$(xrandr --query | awk '/ connected/{print $1}' | sort)"
echo on | sudo tee "$STATUS" >/dev/null
sleep 3
echo "status: $(cat "$STATUS")"
echo "sysfs modes:"; cat "$MODES"
NMODES=$(wc -l < "$MODES")
[[ "$(cat "$STATUS")" == "connected" ]] && ok "sysfs connected" || bad "sysfs NOT connected"
[[ "$NMODES" -ge 4 ]] && ok "sysfs has $NMODES modes" || bad "sysfs has only $NMODES modes"
echo "--- kernel log (last 25 drm/amdgpu lines) ---"
sudo dmesg | grep -iE 'drm|amdgpu|edid' | tail -25

step "4. X/RandR view"
xrandr --query
AFTER_CONNECTED="$(xrandr --query | awk '/ connected/{print $1}' | sort)"
XOUT="$(comm -13 <(echo "$BEFORE_CONNECTED") <(echo "$AFTER_CONNECTED") | head -1)"
echo "new RandR output: '${XOUT}'"
if [[ -z "$XOUT" ]]; then bad "no new RandR output appeared -> Yol A FAILED"; exit 3; fi
ok "RandR output $XOUT appeared"
echo "--- EDID as seen by X (edid-decode) ---"
xrandr --verbose | awk -v o="$XOUT" '$1==o{f=1} f&&/EDID:/{e=1;next} e&&/^\t\t[0-9a-f]+$/{gsub(/[ \t]/,"");printf "%s",$0;next} e{exit}' \
  | xxd -r -p > "$LOGDIR/edid-from-x.bin"
edid-decode "$LOGDIR/edid-from-x.bin" | grep -E 'Display Product Name|DTD|Manufacturer' || echo "(edid-decode unavailable or EDID not exposed)"

step "5. enable: $XOUT 2944x1840 right of eDP"
xrandr --output "$XOUT" --mode 2944x1840 --rate 60 --right-of eDP && ok "xrandr enable" || bad "xrandr enable"
sleep 4
xrandr --listmonitors
xrandr --query | grep -A6 "^$XOUT"
echo
read -r -p ">>> GNOME Ayarlar > Ekranlar'da ikinci monitör (MAYA-IDEATAB / 2944x1840) görünüyor mu? [e/h]: " ANS
echo "USER ANSWER (GNOME Displays shows monitor): $ANS"

step "6. vblank measurement (600 frames)"
"$PROBE" "$CONNECTOR" 600 || { echo "retry with sudo"; sudo "$PROBE" "$CONNECTOR" 600; }

step "7. on/off cycles x5"
for i in 1 2 3 4 5; do
  xrandr --output "$XOUT" --off
  echo detect | sudo tee "$STATUS" >/dev/null; sleep 2
  S_OFF="$(cat "$STATUS")"; X_OFF="$(xrandr --query | grep -c "^$XOUT connected")"
  echo on | sudo tee "$STATUS" >/dev/null; sleep 3
  S_ON="$(cat "$STATUS")"; M_ON="$(wc -l < "$MODES")"
  xrandr --output "$XOUT" --auto --right-of eDP; sleep 3
  MON="$(xrandr --listmonitors | grep -c "$XOUT")"
  echo "cycle $i: off_status=$S_OFF off_xrandr_connected=$X_OFF | on_status=$S_ON on_modes=$M_ON monitor_active=$MON"
done

step "DONE (cleanup follows)"
