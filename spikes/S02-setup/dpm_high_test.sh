#!/usr/bin/env bash
# G5 extra: does forcing AMD DPM to 'high' shorten VCN encode time? Restores the previous level on exit.
# Run in YOUR OWN terminal: bash spikes/S02-setup/dpm_high_test.sh
cd "$(dirname "$0")/../.."
D=$(for c in /sys/class/drm/card[0-9]*; do [[ "$(basename $c)" == *-* ]] && continue; [[ "$(cat $c/device/vendor)" == 0x1002 ]] && echo $c/device; done)
PREV=$(cat $D/power_dpm_force_performance_level); echo "AMD device: $D  previous level: $PREV"
restore() { echo "$PREV" | sudo tee $D/power_dpm_force_performance_level >/dev/null; echo "restored level: $(cat $D/power_dpm_force_performance_level)"; }
trap restore EXIT
sudo -v || exit 1
echo high | sudo tee $D/power_dpm_force_performance_level >/dev/null; echo "level now: $(cat $D/power_dpm_force_performance_level)"
mkdir -p spikes/S02-setup/build/out
OUT=$PWD/spikes/S02-setup/build/out TAG=dpmhigh spikes/S02-vaenc/run_g5_modes.sh 2>&1 | tee spikes/S02-vaenc/logs/g5-dpmhigh-summary.txt
