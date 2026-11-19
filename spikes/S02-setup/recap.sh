#!/usr/bin/env bash
# Re-apply cap_sys_admin to the S02 spike binaries after a rebuild (rebuilding drops file capabilities).
cd "$(dirname "$0")/../.."
for f in spikes/S02-fbprobe/build/fbprobe spikes/S02-vaenc/build/vaenc spikes/S02-setup/build/ffmpeg-kms; do
  [[ -x "$f" ]] && sudo setcap cap_sys_admin+ep "$f" && getcap "$f"
done
