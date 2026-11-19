# S01 vblank probe (throwaway spike)

Measures vblank intervals of one DRM connector on the AMD GPU using
`drmWaitVBlank`. Used to prove a (virtual) output really runs at its
expected refresh rate.

## Build

    mkdir -p spikes/S01-vblank/build && gcc -O2 -Wall -Wextra -std=c11 \
      -o spikes/S01-vblank/build/vblank_probe spikes/S01-vblank/vblank_probe.c \
      $(pkg-config --cflags --libs libdrm) -lm

## Usage

    vblank_probe <connector_name> [count=600]
    ./spikes/S01-vblank/build/vblank_probe eDP-1 120

Connector name is `<type>-<type_id>` as in /sys/class/drm (e.g. `eDP-1`, `DP-5`).
Exit codes: 0 ok, 1 usage/system error, 2 connector not found or has no CRTC.

## Expected output (144 Hz eDP)

    card: /dev/dri/card1
    connector: eDP-1
    crtc_id: ...
    crtc_index: 0
    samples: 119
    mean_ms: 6.9444
    std_ms: <0.1
    min_ms / max_ms: close to mean
    missed: 0
    refresh_hz: 144.000
