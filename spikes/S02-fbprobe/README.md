# fbprobe (S02 spike, throwaway)

Watches the primary plane FB of a DRM connector per vblank and reports FB format/modifier,
plane src/crtc geometry, FB change cadence.

    mkdir -p spikes/S02-fbprobe/build && gcc -O2 -Wall -Wextra -std=c11 -I spikes/S02-common \
      -o spikes/S02-fbprobe/build/fbprobe spikes/S02-fbprobe/fbprobe.c $(pkg-config --cflags --libs libdrm) -lm
    ./spikes/S02-fbprobe/build/fbprobe <conn> <seconds> [--csv out.csv]   # e.g. DP-5

Without CAP_SYS_ADMIN, drmModeGetFB2 returns no handles; w/h/fourcc/modifier are still reported.
Use `setcap cap_sys_admin+ep` on the binary (see S02 setup) for handle access.
CSV columns: idx,t_us,fb_id,changed.
