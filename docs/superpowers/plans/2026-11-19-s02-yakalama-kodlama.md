# S02 — Yakalama ve Kodlama Fizibilitesi: Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking. Subagents: `model: sonnet`, `effort: medium`.

**Hedef:** DP-5 sanal ekranının scanout FB'sini kopyasız alıp VCN4'te kodlayabildiğimizi ve sürelerin hedefe uyduğunu ölçmek (G3, G4, G5, G11, G12, G13). Ardından karar.md'de import, SPS, RC ve K-23 yollarını kesinleştirmek ve S03 için test akışlarını üretmek.

**Mimari:** karar.md K-04, K-05, K-07…K-10, K-23. Akış: KMS plane FB → dmabuf → VA surface (DRM_PRIME_2) → VPP NV12 → HEVC EncSlice.

**Teknoloji:** C11, libdrm 2.4.125, libva 2.20 (Mesa 25.2.8 radeonsi), FFmpeg 6.1.1 (yalnızca spike/ölçüm), xdotool, xterm, ffplay.

**Spec:** `/karar.md`, `/sessions/S02-yakalama-kodlama-fizibilitesi.txt`

## Global Kısıtlar
- Tüm kod `spikes/S02-*/` altında kalır. `host/` altına hiçbir şey yazılmaz.
- `card2` ve `renderD129` sabit yazılmaz. AMD, vendor `0x1002` ile bulunur.
- NVENC yok. Android yok.
- Ayrıcalık ve sudo:
  - sudo bir TTY gerektiriyor. Tüm sudo adımları tek bir betikte toplanır (`spikes/S02-setup/s02_privileged_setup.sh`) ve kullanıcı bu betiği kendi terminalinde çalıştırır.
  - Spike ikililerine ve ffmpeg kopyasına `setcap cap_sys_admin+ep` uygulanır (onaylı). Dosya yetenekleri ikili yeniden derlenince kaybolur.
  - `card2-DP-5/status` dosyası reboot'a kadar kullanıcıya `chown` edilir. Böylece açma/kapama sudo'suz yapılabilir. Reboot'ta root'a döner.
- Sanal ekran açma: `echo on > status`, ardından `xrandr --output DisplayPort-4 --mode <m> --right-of eDP`. Kapama: `xrandr --off`, ardından `echo off > status` (G1).
- Oturum sonunda sanal ekran kapalı, eDP 144 Hz.
- Ölçüm belgeleri şunları içerir: tarih, kernel 7.0.0-43, Mesa 25.2.8, tam komut, ham sayılar, sonuç (GEÇTİ / YEDEK SEÇİLDİ), karar etkisi.

## İnceleme Odağı
1. **DCC/tiled modifier'ın VA'ya içe aktarılamaması** (K-04'ün ana riski). Test: G4 debug logu ve vaenc import; başarısızsa EGL yedek spike'ı.
2. **TearFree "auto" durumunda tek büyük FB:** yanlış boyut veya kırpma. Test: G3 OFF/ON karşılaştırması ve SRC_* özellikleri.
3. **Mod değişiminde FB/plane değişmesi** (vaenc eski fd'yi kullanırsa çöp üretir). Test: G5'te her mod için yeni çalıştırma ve fb boyutu kontrolü.
4. **Driver'ın packed SPS'i sessizce yok sayması.** Test: G11 `trace_headers` alan karşılaştırması.
5. **eDP 144 Hz'in 60 Hz çıkışta düzensiz flip üretmesi.** Test: G13 histogramı.

---

### Görev 1: Kurulum ve VA yetenekleri
- [ ] **Adım 1 (kullanıcı terminali):** `sudo apt install -y libva-dev vainfo xdotool`. Geri alma: `sudo apt remove libva-dev vainfo xdotool`.
- [ ] **Adım 2:** `vainfo --display drm --device /dev/dri/<AMD renderD>` çıktısı `docs/olcumler/G4-va-import.md` ekine kaydedilir. Beklenen: `VAProfileHEVCMain : VAEntrypointEncSlice`, AV1 ve H264 EncSlice, `VideoProc`.

### Görev 2: `spikes/S02-common/` — ortak yardımcılar ve içerik üretici
**Dosyalar:**
- `spikes/S02-common/kms_util.h`: header-only C11
  - `int kms_open_amd(char *path_out, size_t n)`
  - `int kms_find(int fd, const char *conn_name, uint32_t *crtc_id, int *crtc_index, uint32_t *plane_id)`: primary plane (`type` özelliği = 1 ve `crtc_id` eşleşmesi)
  - `int kms_plane_fb(int fd, uint32_t plane_id, uint32_t *fb_id, struct kms_src *src)`
  - `int kms_wait_vblank(int fd, int crtc_index, uint64_t *t_us)`
- `spikes/S02-common/activity.sh`: `activity.sh <static|scroll|type|video> <seconds> [x_offset]`
  - scroll → `xterm -geometry 230x70+X+0 -e 'yes | nl'`
  - type → xterm + `xdotool type --delay 30`
  - video → `ffplay -left X -top 0 -x 2944 -y 1840 -f lavfi testsrc2=s=1920x1200:r=60 -loglevel quiet`
  - Süre dolunca süreçleri öldürür. X ofseti varsayılanı `xrandr`'dan okunan eDP genişliğidir.
- `spikes/S02-common/vout.sh`: `vout.sh on <mode> | off | tearfree <on|off|auto>` (G1 komutları, sudo'suz; status dosyası chown'lu)

### Görev 3: `spikes/S02-fbprobe/fbprobe.c` (G3, G13)
- CLI: `fbprobe <conn> <seconds> [--csv out.csv]`
- Her vblank'te: fb_id, değişti mi, t_us. Her yeni fb_id için `drmModeGetFB2` ile w, h, fourcc (4cc metni), modifier (hex + vendor/DCC çözümü: AMD modifier'ında `AMD_FMT_MOD_GET(DCC, m)` ve `TILE`), pitches/offsets, plane sayısı. Handle'lar `drmCloseBufferHandle` ile kapatılır.
- CRTC x/y, plane SRC_X/Y/W/H ve CRTC_W/H okunur.
- Özet: vblank sayısı, değişim sayısı, benzersiz fb_id sayısı, değişim aralığı histogramı (ms, 1 ms kovalar), p50/p95, 16.7 ms ± 1 dışındaki oran.
- Derleme: `gcc -O2 -Wall -Wextra -std=c11 fbprobe.c $(pkg-config --cflags --libs libdrm) -lm`, uyarısız.

### Görev 4: `spikes/S02-vaenc/vaenc.c` (G5, G11, G12)
- CLI: `vaenc <conn> --frames N [--qp Q | --qp-pattern 22,30,40] [--packed-headers] [--quality L] [--out f.hevc] [--rc cqp|vbr --bitrate B --maxframe BYTES]`
- Akış:
  - KMS plane FB → `drmPrimeHandleToFD` → `vaCreateSurfaces`. Biçim `VA_RT_FORMAT_RGB32`, attrib `VASurfaceAttribMemoryType=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2` ve `VASurfaceAttribExternalBufferDescriptor` (`VADRMPRIMESurfaceDescriptor`: fourcc, w, h, objects[0]{fd, size, drm_format_modifier}, layers[0]{drm_format, num_planes=1, object_index, offset, pitch}).
  - Önbellek fb_id ile.
  - VPP: `VAProfileNone/VAEntrypointVideoProc`, çıkış NV12 havuzu 3. `VAProcPipelineParameterBuffer`: `surface_color_standard = VAProcColorStandardBT709`, `output_color_standard = BT709`, `output_color_properties.color_range = VA_SOURCE_RANGE_REDUCED`.
  - Encode: `VAProfileHEVCMain`, `VAEntrypointEncSlice`, `VA_RC_CQP` (veya VBR), low-delay P (`ip_period=1`, `intra_period=intra_idr_period=UINT32_MAX` eşdeğeri büyük değer), 1 referans, tek slice, coded boyut 8'in katına yuvarlanır (1380 → 1384).
  - Her kare için QP: `pic_init_qp` ve `slice_qp_delta` ile.
  - `--packed-headers`: VPS/SPS/PPS host bitwriter'ı ile üretilir (`sps_max_num_reorder_pics[0]=0`, `sps_max_dec_pic_buffering_minus1[0]=1`, `sps_max_latency_increase_plus1[0]=0`, VUI `colour_primaries=transfer=matrix=1`, `video_full_range_flag=0`, conformance window) ve `VAEncPackedHeaderSequence` olarak gönderilir.
  - Kare tetikleme: her kare için `kms_wait_vblank`, sonra güncel fb_id ile import (yeni değilse önbellekten).
- Zamanlama (CLOCK_MONOTONIC, µs): t_import, t_vpp (sync dahil), t_encode (vaBeginPicture → vaSyncBuffer bitişi), toplam. Sonda p50/p95/max ve kare başı boyut. `--csv` ile ham değerler.
- Yetenek dökümü: `VAConfigAttribEncPackedHeaders`, `RateControl`, `EncQualityRange`, `EncMaxRefFrames`, `EncSliceStructure`, `MaxFrameSize`, `EncIntraRefresh`.
- Derleme: `gcc -O2 -Wall -Wextra -std=c11 vaenc.c $(pkg-config --cflags --libs libva libva-drm libdrm) -lm`, uyarısız.

### Görev 5: Ayrıcalık kurulumu (kullanıcı terminali, tek betik)
- [ ] `spikes/S02-setup/s02_privileged_setup.sh`:
  1. `edid_firmware` parametresi boşsa yeniden yazılır.
  2. `sudo chown $USER /sys/class/drm/<AMD>-DP-5/status` (reboot'ta geri döner).
  3. `cp /usr/bin/ffmpeg spikes/S02-setup/build/ffmpeg-kms`.
  4. `sudo setcap cap_sys_admin+ep` uygulanır: `fbprobe`, `vaenc`, `ffmpeg-kms`.
  5. `getcap` ile doğrulanır.
  - Geri alma: `setcap -r <f>`, build dizinini sil, reboot.

### Görev 6: G3 ve G13 ölçümleri → `G3-scanout-fb.md`, `G13-karisik-kadans.md`
- [ ] TearFree `auto` / `off` / `on` × (static, scroll, video) 10 s → fbprobe özetleri tabloya.
- [ ] G13: TearFree on, scroll 20 s, eDP 144 Hz ve 60 Hz (`xrandr --output eDP --mode 1920x1080 --rate 60`, sonra `--rate 144`) → histogram ve 16.7±1 ms dışı oran. K-23 varsayılan önerisi.

### Görev 7: G4 → `G4-va-import.md`
- [ ] `ffmpeg-kms -v debug -device /dev/dri/<card> -f kmsgrab -crtc_id <id> -framerate 60 -i - -vf 'hwmap=derive_device=vaapi,scale_vaapi=format=nv12' -c:v hevc_vaapi -bf 0 -g 100000 -rc_mode CQP -qp 24 -async_depth 1 -t 20 g4.hevc` (scroll içerik), eşzamanlı `pidstat -u -p <pid> 1`.
- [ ] Logdan modifier ve hwmap başarısı. `ffprobe` ile kare sayısı ve türleri.
- [ ] Başarısızsa: `spikes/S02-eglimport/` (EGL dmabuf import kanıtı).

### Görev 8: G5, G11, G12 → üç belge
- [ ] G5: 4 mod × `vaenc --frames 300 --qp 26` (scroll içerik). p50/p95 tablosu. `--quality` varsa en hızlı değerle tekrar. AV1 kaba karşılaştırması: aynı içerikte `ffmpeg-kms … -c:v av1_vaapi` ile `hevc_vaapi`, `-async_depth 1 -benchmark` (kare/s ve CPU). Doğrudan AV1 spike yazılmaz, yöntem belgeye not edilir.
- [ ] G11:
  - (a) `vaenc --packed-headers` çıktısı `trace_headers` → hedef alanlar var mı?
  - (b) packed'siz çıktının alanları (driver varsayılanı)
  - (c) 2208x1380'de conformance window
- [ ] G12: `vaenc --qp-pattern 22,30,40,30` → `trace_headers` slice QP ve kare boyutları. VBR + `--maxframe` (destekleniyorsa) → kare boyutu tavanı ölçümü.

### Görev 9: S03 test akışları → `docs/olcumler/test-akislari/` (+ README commit)
- [ ] Masaüstü kaydırma, 4 mod × 10 s: `ffmpeg-kms` kmsgrab → `hevc_vaapi` (B=0, `-g 100000`, `-qp 26`), `av1_vaapi`, `h264_vaapi -profile:v high -level 52`. Annex-B `.hevc` / `.h264`, AV1 `.ivf`.
- [ ] Renk deseni (lavfi, 2944x1840): 4 çubuk Y=16/235 ve 0/255. Bir dosya limited etiketli (`-color_range tv`), biri full (`-color_range pc`). HEVC ile.
- [ ] Kırpma deseni, 4 mod: siyah zemin, en dış 1 px kırmızı çerçeve, 2. px yeşil (lavfi `drawbox`). HEVC.
- [ ] README: her dosya için tam üretim komutu.

### Görev 10: Karar güncellemesi ve kapanış
- [ ] karar.md güncellenir: K-04, K-08, K-09 (AV1 notu), K-10, K-23, ilgili [FAZ-0 TESTİ] etiketleri, §6 sonuçları, §13 kaydı. Değerler değiştiyse planlama.md §3.4 de güncellenir.
- [ ] ilerleme.md: Kalıcı Bilgiler (FB formatı/modifier, import, SPS, RC), oturum kaydı.
- [ ] Sanal ekran kapatılır (`vout.sh off`), eDP 144 Hz doğrulanır.
- [ ] Commit: `docs(s02): capture/encode feasibility results` (+ Co-Authored-By satırı).
