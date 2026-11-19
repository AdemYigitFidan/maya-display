# G4 — VA-API Kopyasız Import + Kodlama

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **Ortam:** Mesa 25.2.8 radeonsi VA (VA-API 1.20), FFmpeg 6.1.1. TearFree on, DP-5 2944×1840.
- **Sonuç:** ✅ **GEÇTİ.** Scanout dmabuf (GFX11 tiled, `0x0200000010401b04`) doğrudan `VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2` ile içe aktarılıyor. **EGL yedeği gerekmiyor.**

## VA yetenekleri
- `vainfo` (ek: `docs/olcumler/ekler/vainfo-amd.txt`): HEVCMain/Main10, AV1Profile0 ve H264 (CB/Main/High) için EncSlice, VideoProc mevcut.
- `vaenc` yetenek dökümü (`spikes/S02-vaenc/logs/*.log`):

| Öznitelik | Değer |
|---|---|
| RateControl | CBR, VBR, **CQP**, QVBR |
| EncPackedHeaders | SEQUENCE, PICTURE, SLICE, MISC, RAW_DATA |
| EncMaxRefFrames | L0=1, L1=0 |
| EncSliceStructure | ARBITRARY_MB, EQUAL_ROWS, EQUAL_MULTI_ROWS |
| EncQualityRange | 32 |
| MaxFrameSize | var |
| EncIntraRefresh | ROLLING_COLUMN, ROLLING_ROW, P_FRAME |
| HEVC features | amp, sao, strong_intra, constr_intra, transform_skip, cu_qp_delta var; temporal_mvp yok; CTB 64, min CB 8, max TB 32 |

## FFmpeg kmsgrab yolu (20 s, kaydırma içeriği)
```bash
ffmpeg-kms -v debug -device /dev/dri/card2 -f kmsgrab -crtc_id 368 -framerate 60 -i - \
  -vf 'hwmap=derive_device=vaapi,scale_vaapi=format=nv12' -c:v hevc_vaapi -bf 0 -g 100000 \
  -rc_mode CQP -qp 24 -async_depth 1 -t 20 g4.hevc
```
- Log: `Template framebuffer is 443: 2944x1840 format 34325258 modifier 200000010401b04` → `hwmap drm_prime -> vaapi` başarılı.
- **1199 kare / 20 s** (60 fps), 1 I + 1198 P, B yok.
- **CPU ortalama %4.6** (tek çekirdek, ffmpeg-kms süreci; demux/mux dahil, `pidstat`).
- Bit hızı ≈4.1 Mbps (QP 24, xterm kaydırma + duvar kâğıdı).
- Görsel doğrulama: kare 300 PNG'ye çıkarıldı. Duvar kâğıdı ve xterm doğru renk ve geometride, bozulma yok.

## Doğrudan libva yolu (`vaenc`)
- İlk hata: `VADRMPRIMESurfaceDescriptor.fourcc` alanına DRM fourcc'si (XR24) yazılmıştı → `resource allocation failed`. Doğrusu **VA fourcc** (`VA_FOURCC_BGRX`); `layers[].drm_format` ise DRM fourcc'si. Ayrıca `VASurfaceAttribPixelFormat` eklendi. Sonrasında import ✅, kare başı import ≈0.19 ms (fb_id başına bir kez; 2 buffer döndüğü için kalıcı durumda 0).
- TearFree **off** iken FB 3 düzlemli DCC (main + DCC + retile) olur. Bu durum import edilmedi ve test edilmedi. Ürün TearFree on'u zorunlu kılar (K-04), bu yol gerekmez.
