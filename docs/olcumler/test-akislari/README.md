# S03 için Çözücü Test Akışları

Bu dizindeki medya dosyaları **git'e girmez** (`.gitignore`), yalnızca bu README commit'lenir. Hepsi tek komutla yeniden üretilir:

```bash
# Ön koşul: S02 ayrıcalık kurulumu (setcap'li ffmpeg-kms, DP-5 status chown) + sanal çıkış 2944x1840, TearFree on
spikes/S02-common/vout.sh on 2944x1840 && xrandr --output DisplayPort-4 --set TearFree on
spikes/S02-streams/gen_test_streams.sh        # ~1 dk 40 s, ~54 MB
```

Üretim: 2026-11-19, kernel 7.0.0-43, Mesa 25.2.8, FFmpeg 6.1.1. Tam komutlar `spikes/S02-streams/gen_test_streams.sh` içinde, ham log `spikes/S02-streams/gen.log`.

## Dosyalar

| Dosya | Codec / boyut | Kare | Nasıl üretildi | Kullanım (S03) |
|---|---|---|---|---|
| `desktop_2944x1840.hevc` | HEVC Main, 2944×1840, BT.709 limited | 600 (10 s) | **Gerçek VCN4 çıktısı:** kmsgrab DP-5 → `hevc_vaapi` CQP 26, B=0, tek IDR, packed SPS (`sps_max_dec_pic_buffering_minus1=1`, `reorder=0`) | G6 native gecikme |
| `desktop_2944x1840.ivf` | AV1 Main, 2944×1840 | 600 | Gerçek VCN4: `av1_vaapi` CQP 128, B=0 | G6 AV1 |
| `desktop_2944x1840.h264` | H.264 High **@5.2**, 2944×1840 | 600 | Gerçek VCN4: `h264_vaapi` CQP 24, B=0 | G6 H.264 level 5.2 |
| `desktop_{2208x1380,1960x1224,1472x920}.hevc` | HEVC, ilgili mod | 600 | Native kaydın Lanczos ölçeklemesi → `libx265` (bframes=0, ref=1, keyint=-1, rc-lookahead=0, QP 26) | G6 diğer modlar |
| `desktop_{…}.ivf` | AV1, ilgili mod | 600 | → `libsvtav1` (pred-struct=1 low-delay, preset 10, CRF 30) | G6 |
| `desktop_{…}.h264` | H.264 High @5.2, ilgili mod | 600 | → `libx264` (zerolatency, bf=0, refs=1, QP 24) | G6 |
| `color_bars_limited_tag.hevc` | HEVC kayıpsız, 2944×1840, `color_range=tv` | 120 | Y = 16 / 235 / 0 / 255 dört dikey çubuk, Cb=Cr=128 | G8 |
| `color_bars_full_tag.hevc` | Aynı pikseller, `color_range=pc` | 120 | Aynı | G8 |
| `crop_{4 mod}.hevc` | HEVC kayıpsız, tam mod boyutu | 120 | Siyah zemin, en dışta 2 px kırmızı, içte 2 px yeşil halka | G10 |

## Notlar
- **Ölçeklenmiş modlar neden yazılım kodlayıcıyla?** FFmpeg 6.1 `hevc_vaapi` + Mesa 25.2.8, genişliği 64'e hizalarken conformance window'u yanlış yazıyor: 2208×1380 → çıktı **2240×1388** (G11 belgesi). Çözücü testi doğru boyut gerektirdiği için bu modlar libx265/libsvtav1/libx264 ile üretildi. Native boyut (2944=46·64, 1840=115·16) hizalı olduğu için gerçek VCN çıktısı kullanıldı.
- **Beklenen renk sonucu (G8):**
  - `limited_tag`: 16 → siyah, 235 → beyaz, 0 ve 255 kırpılır (siyah/beyaz).
  - `full_tag`: dört değer de ayrı gri tonları olarak görünmeli.
- **Kırpma (G10):** Kırmızı halka ekranın tam kenarında, 2 px kalınlıkta olmalı. Alt veya sağ kenarda çöp satır ya da eksik halka hata demektir.
- Raw `.hevc` / `.h264` Annex-B'dir, zaman damgası yoktur. Probe uygulaması AU'ları 60 fps ile kendisi besler.
