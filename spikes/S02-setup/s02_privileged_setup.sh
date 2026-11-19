#!/usr/bin/env bash
# S02 — one-shot privileged setup. Run in YOUR OWN terminal (sudo asks for the password once):
#   bash spikes/S02-setup/s02_privileged_setup.sh
# What it does (everything is undone by a reboot except the setcap'd files, which live only in spikes/*/build/):
#   1. re-writes drm.edid_firmware if empty (it resets on reboot)
#   2. chown $USER the AMD DP-5 sysfs 'status' file (reverts to root on reboot) -> virtual output on/off without sudo
#   3. copies /usr/bin/ffmpeg to spikes/S02-setup/build/ffmpeg-kms
#   4. setcap cap_sys_admin+ep on fbprobe, vaenc, ffmpeg-kms (needed for KMS framebuffer handles)
# Undo: setcap -r <file> (or delete spikes/*/build), reboot for the sysfs changes.
set -u
CONNECTOR="${1:-DP-5}"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
LOGDIR="$REPO/spikes/S02-setup/logs"; mkdir -p "$LOGDIR" "$REPO/spikes/S02-setup/build"
exec > >(tee -a "$LOGDIR/setup-$(date +%Y%m%d-%H%M%S).log") 2>&1

CARD=""
for c in /sys/class/drm/card[0-9]*; do
  [[ "$(basename "$c")" == *-* ]] && continue
  [[ "$(cat "$c/device/vendor" 2>/dev/null)" == "0x1002" ]] && CARD="$(basename "$c")"
done
STATUS="/sys/class/drm/$CARD-$CONNECTOR/status"
echo "AMD card: $CARD  status file: $STATUS"
sudo -v || exit 1

echo "== 1. edid_firmware"
if [[ -z "$(cat /sys/module/drm/parameters/edid_firmware)" ]]; then
  echo "$CONNECTOR:edid/maya-ideatabpro.bin" | sudo tee /sys/module/drm/parameters/edid_firmware >/dev/null
fi
echo "edid_firmware='$(cat /sys/module/drm/parameters/edid_firmware)'"
[[ -f /lib/firmware/edid/maya-ideatabpro.bin ]] || sudo install -D -m644 "$REPO/host/tools/edid/maya-ideatabpro.bin" /lib/firmware/edid/maya-ideatabpro.bin

echo "== 2. chown $USER $STATUS (until reboot)"
sudo chown "$USER" "$STATUS" && ls -l "$STATUS"

echo "== 3. ffmpeg copy"
cp /usr/bin/ffmpeg "$REPO/spikes/S02-setup/build/ffmpeg-kms"

echo "== 4. setcap cap_sys_admin+ep"
for f in "$REPO/spikes/S02-fbprobe/build/fbprobe" "$REPO/spikes/S02-vaenc/build/vaenc" "$REPO/spikes/S02-setup/build/ffmpeg-kms"; do
  if [[ -x "$f" ]]; then sudo setcap cap_sys_admin+ep "$f" && getcap "$f"
  else echo "SKIP (not built yet): $f"; fi
done
echo "== done"
