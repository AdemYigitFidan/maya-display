# S02-vaenc: libva HEVC encode probe (throwaway spike)

Captures the primary plane FB of a connector each vblank, imports it into VA-API via
`VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2` (multi-plane descriptor, modifier passed through),
converts RGB->NV12 with VPP (BT.709, full -> limited range) and encodes HEVC Main low-delay P
(IDR first, then P frames, 1 L0 ref, single slice). Prints a VA capability dump, timing percentiles
(t_import, t_vpp, t_encode, t_total) and frame sizes.

## Build
    mkdir -p spikes/S02-vaenc/build && gcc -O2 -Wall -Wextra -std=c11 -I spikes/S02-common \
      -o spikes/S02-vaenc/build/vaenc spikes/S02-vaenc/vaenc.c \
      $(pkg-config --cflags --libs libva libva-drm libdrm) -lm

Needs `libva-dev`, `libdrm-dev`. Run needs CAP_SYS_ADMIN (`setcap cap_sys_admin+ep`, lost on rebuild).

## Usage
    vaenc eDP-1 --frames 1                       # no root: capability dump, then "no FB handles"
    vaenc DisplayPort-4 --frames 300 --mode-check 1920x1080 --qp 28 --out /tmp/a.hevc --csv /tmp/a.csv
    vaenc DisplayPort-4 --frames 120 --qp-pattern 20,30,40 --qp-mode delta --out /tmp/q.hevc
    vaenc DisplayPort-4 --frames 120 --packed-headers --out /tmp/p.hevc
    vaenc DisplayPort-4 --frames 120 --rc vbr --bitrate 8000000 --maxframe 200000 --quality 16

`--qp-mode init` (default): pic_init_qp=Q, slice_qp_delta=0. `delta`: pic_init_qp=26, slice_qp_delta=Q-26.
Verify which one affects the real slice QP with `ffmpeg -bsf trace_headers` / `h265_metadata`.
Connector name is the DRM name (e.g. `eDP-1`, `DP-5`). Render node is matched to the card by PCI device.

## Known limitations
- Frame size is fixed at the first frame (plane SRC_W/H); size change aborts. Coded size is aligned to 8, cropped via conformance window.
- Import cache is keyed by fb_id (max 16 entries, round-robin eviction). Surfaces keep the dmabuf fd of object 0.
- With `--packed-headers` VPS+SPS (+PPS if no PICTURE bit... otherwise PPS as separate Picture header) are sent on IDR only,
  with pic_init_qp of the IDR in the PPS; later frames may disagree in `--qp-mode init`. Driver may ignore them.
- SPS: log2_max_poc_lsb=8, num_short_term_ref_pic_sets=0, TMVP off, PCM off, AMP/SAO only if driver REQUIRES them. No SEI, no AUD.
- No B frames, no multi-slice, no HDR; VBR MaxFrameSize misc buffer only if the driver advertises it (value passed in bits).
- t_encode includes vaMapBuffer (implicit sync); t_total spans plane-FB read to encode done (vblank wait excluded).
