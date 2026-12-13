# maya_mirror — Ana Uygulama Planı (planlama.md)

> **Ajanlar için:** Her oturum başında bu dosyayı, `CLAUDE.md`'yi, `karar.md`'yi ve `sessions/ilerleme.md`'yi oku.
> Oturumun kendi ayrıntılı görev planını `superpowers:writing-plans` ile `docs/superpowers/plans/` altına yaz. Uygulamayı `superpowers:subagent-driven-development` ile yap. Alt ajanlar **her zaman `model: sonnet`, `effort: medium`** ile çalışır.

**Hedef:** Lenovo Idea Tab Pro'yu USB kablo ile Ubuntu 24.04 (X11) laptopa gerçek, genişletilmiş, 60 Hz'lik ikinci monitör olarak bağlayan **v1.0 final sürümünü** çıkarmak. Kapsama kurulabilir host paketi ve APK dahildir.

**Mimari:** Ayrıntılar `karar.md` K-01…K-23'te. Akış şöyle:
- AMD DP-N konnektörü zorla bağlı + EDID firmware
- KMS plane FB (dmabuf, kopyasız)
- VA-API VPP + VCN4 HEVC (host tarafı CQP hız kontrolü)
- `adb reverse` TCP (video 27183, kontrol 27184)
- NDK AMediaCodec → AImageReader → GLES (ölçek + zoom + imleç) → SurfaceView

**Teknoloji:**
- Host: C++20, CMake + Ninja, libdrm, libva, xcb, libudev, GoogleTest
- Araçlar: Python 3.12 + pytest
- Android: Kotlin + NDK (C++20), Gradle wrapper

**Spec:** `/karar.md` (tek doğru kaynak). Bu plan karar.md'ye dayanır. İkisi çelişirse karar.md geçerlidir ve çelişki karar.md §13 Değişiklik Kaydı'na işlenerek giderilir.

---

## 1. Oturum Haritası

| Oturum | Dosya | Başlık | Kilometre taşı | Kapılar | Ön koşul |
|---|---|---|---|---|---|
| S01 | `S01-altyapi-ve-sanal-ekran-fizibilitesi.txt` | Repo altyapısı, EDID üretici, sanal ekran fizibilitesi | M0a | G1, G2 | — |
| S02 | `S02-yakalama-kodlama-fizibilitesi.txt` | KMS yakalama, VA import, VCN4 encode, VUI, kare başı QP, kadans | M0b | G3, G4, G5, G11, G12, G13 | S01 (G1 geçti) |
| S03 | `S03-tablet-fizibilitesi.txt` | Android SDK/NDK kurulumu, tablet çözücü, renk, panel, kırpma testleri | M0c | G6, G8, G9, G10 | S01 (repo). S02 test akışları tercih edilir |
| S04 | `S04-tasima-fizibilitesi-ve-faz0-kapanisi.txt` | adb vs AOA ölçümü, Faz 0 kapanışı, karar.md kesinleştirme | M0d | G7 | S02, S03 |
| S05 | `S05-protokol-ve-host-iskeleti.txt` | `maya_proto`, host CMake iskeleti, ortak altyapı, test araçları | M1a | — | S04 |
| S06 | `S06-host-sanal-cikis-yakalama-kare-saati.txt` | VirtualOutput, KmsPlaneCapture, FramePacer | M1b | — | S05 |
| S07 | `S07-host-renk-kodlama-hiz-kontrolu.txt` | VA import/VPP, HEVC encoder, RateController, HevcHeaderWriter (packed VPS/SPS/PPS/slice), VCN saat yükseltme | M1c | — | S06 |
| S08 | `S08-host-tasima-kontrol-imlec.txt` | AdbClient, soketler, VideoSender, ControlChannel, CursorTracker, Session | M1d + M2 (host) | — | S07 |
| S09 | `S09-android-istemci-cekirdegi.txt` | Android uygulaması: ağ, çözücü, render, kontrol | M1e + M2 (istemci) | — | S05 (S08 ile paralel olabilir) |
| S10 | `S10-uctan-uca-entegrasyon-ve-kpi.txt` | E2E birleştirme, telemetri, ilk KPI ölçümü | M1 + M2 kapanışı | — | S08, S09 |
| S11 | `S11-yasam-dongusu-otomasyonu.txt` | udev, systemd, tak/çıkar, mod değişimi, yetkiler, K-23 | M3 | — | S10 |
| S12 | `S12-buyutme.txt` | Ölçek filtreleri, pinch-zoom, imleci takip, ayarlar | M4 | — | S10 (S11 ile sıra değişebilir) |
| S13 | `S13-saglamlastirma-ve-performans.txt` | Hata kurtarma, 8 saat dayanıklılık testi, güç, KPI-r2 | M5a | — | S11, S12 |
| S14 | `S14-paketleme-belgeler-v1.txt` | .deb, APK, kurulum belgeleri, temiz kurulum testi, v1.0.0 etiketi | M5b | — | S13 |
| S15 (koşullu) | `S15-opsiyonel-iyilestirmeler.txt` | Kapsam (S04 kararı): **yalnızca doğrudan SurfaceView geçiş modu** (S09/S10'da GLES geçişi ≥1 kare ekliyorsa). AOA ⏭ (G7), AV1 ⏭ (G5/G6) | M6 | — | S14, ölçüm kanıtı |

**Kritik yol:** S01 → S02 → S04 → S05 → S06 → S07 → S08 → S10 → S11 → S13 → S14
**Paralel olabilenler:**
- S03, S02 ile değişebilir.
- S09, S05'ten sonra S06–S08 ile paralel ilerleyebilir.
- S12, S11 ile yer değiştirebilir.

**v1.0 için zorunlu:** S01–S14. S15 yalnızca Faz 0 / KPI ölçümleri kazanç gösterirse yapılır.

---

## 2. Ortak Oturum Protokolü (her oturumda aynen uygulanır)

**Başlangıç:**
1. `CLAUDE.md`, `karar.md`, `sessions/planlama.md` (özellikle kendi oturumunun §4 bölümü) ve `sessions/ilerleme.md` okunur.
2. `git status`, `git log --oneline -15` çalıştırılır. Önceki oturumun "Çıkış ölçütleri" `ilerleme.md`'de ✅ mi kontrol edilir. Değilse kullanıcıya bildirilir ve eksik tamamlanmadan ilerlenmez.
3. Kullanıcıya 5–8 satırlık "Nerede kaldık / bu oturumda ne yapacağız" özeti verilir.

**Planlama:**
4. `superpowers:writing-plans` ile bu oturumun ayrıntılı görev planı yazılır: `docs/superpowers/plans/YYYY-MM-DD-sNN-<konu>.md`. Planda TDD adımları, tam dosya yolları ve imzalar bulunur. Bu dosyadaki §3 Ara Yüz Sözleşmesi'ne birebir uyulur.
5. Kullanıcıya plan özeti gösterilir ve onay alınır.

**Uygulama:**
6. `superpowers:subagent-driven-development` kullanılır. Her görev için yeni bir alt ajan (**sonnet / medium**) uygulama yapar, ayrı bir alt ajan (**sonnet / medium**) inceleme yapar. Opus orkestra şefidir: koordine eder, birleştirir, kullanıcıyla konuşur.
7. Saf mantık içeren her birim **TDD** ile yazılır (önce başarısız test). Donanıma bağlı birimler için **entegrasyon testi veya ölçüm betiği** yazılır.
8. Sistem değişiklikleri (`sudo`, `/etc`, `/lib/firmware`, GRUB, sysfs, `setcap`, `apt install`) **her seferinde kullanıcı onayıyla** yapılır. Önce komut ve geri alma adımı gösterilir.
9. Kütüphane/API soruları için Context7 kullanılır (libva, libdrm, xcb, MediaCodec, NDK, Gradle/AGP).
10. Bitmiş sayılmadan önce `superpowers:verification-before-completion` uygulanır: komutlar çalıştırılır, çıktı kanıt olarak gösterilir.

**Kapanış:**
11. `sessions/ilerleme.md` güncellenir:
    - oturum durumu
    - yapılanlar
    - yapılamayanlar ve nedeni
    - ölçüm özetleri
    - açık sorunlar
    - bir sonraki oturuma notlar
12. Bir karar değiştiyse `karar.md` ilgili K-xx maddesi güncellenir ve **§13 Değişiklik Kaydı**'na tarih, gerekçe ve etkilenen oturumlar yazılır. Plan etkileniyorsa bu dosyanın ilgili bölümü de güncellenir.
13. Commit atılır (İngilizce conventional commit, sonunda `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`). Sadece kullanıcı isterse push yapılır.
14. Kullanıcıya kapanış raporu verilir: ne bitti, kanıt, sıradaki oturum dosyası.

**Reboot gerekirse:** Durum `ilerleme.md`'ye "REBOOT BEKLİYOR: <ne test edilecek>" olarak yazılır. Kullanıcıya reboot sonrası `claude --continue` ile aynı oturuma dönmesi söylenir.

**Oturum bitmeden bağlam dolarsa:** Otomatik özetleme devam eder. Yine de her büyük görevden sonra `ilerleme.md`'ye ara not düşülür.

---

## 3. Ara Yüz Sözleşmesi (oturumlar arası sabit isimler ve değerler)

Bu bölüm oturumlar arasında **kontrattır**. Değiştirmek gerekirse önce burada ve karar.md §13'te güncellenir.

### 3.1 Dizinler ve dosyalar
```
maya_mirror/
├── CLAUDE.md  karar.md  .gitignore  .clang-format  README.md
├── sessions/                 # planlama.md, ilerleme.md, SNN-*.txt
├── docs/
│   ├── olcumler/             # G1-…md … G13-…md, KPI-r1.md, KPI-r2.md, SOAK-8h.md
│   ├── superpowers/plans/    # oturum başına ayrıntılı planlar
│   └── KURULUM.md KULLANIM.md SORUN-GIDERME.md   (S14)
├── protocol/
│   ├── maya_proto.h          # C11 uyumlu sabitler + paketli struct'lar
│   ├── maya_proto_codec.hpp  # header-only C++20 serileştir/çöz
│   ├── PROTOCOL.md
│   └── tests/                # GoogleTest (host'ta derlenir)
├── host/
│   ├── CMakeLists.txt        # hedefler: maya_core (static), maya-hostd, maya_tests, maya-testsend, maya-testrecv
│   ├── src/common/           # log.hpp, clock.hpp, unique_fd.hpp, result.hpp, config.*, drm_device.* (S06)
│   ├── src/output/           # virtual_output.hpp/.cpp
│   ├── src/capture/          # kms_plane_capture.hpp/.cpp
│   ├── src/clock/            # frame_pacer.* (saf durum makinesi), frame_loop.* (epoll: XDamage + vblank)
│   ├── src/encode/           # va_context, frame_converter (IFrameConverter), va_dmabuf_converter, encoder (IEncoder), hevc_encoder, bitio, hevc_headers, hevc_sps_parse, rate_controller, gpu_clock_boost, encode_pipeline
│   ├── src/cursor/           # cursor_tracker.hpp/.cpp
│   ├── src/transport/        # adb_client, stream_server, video_sender
│   ├── src/control/          # control_channel.hpp/.cpp
│   ├── src/daemon/           # session.*, session_state.* (S11), main.cpp
│   ├── tests/                # birim + entegrasyon testleri (GoogleTest)
│   ├── tools/edid/           # gen_edid.py, test_gen_edid.py, maya-ideatabpro.bin
│   ├── tools/testsend/ tools/testrecv/
│   └── packaging/            # udev/ systemd/ firmware/ initramfs/ grub/ deb/
├── android/                  # Gradle kökü; app/ modülü
│   └── app/src/main/{kotlin/dev/mayamirror/client/, cpp/}
└── spikes/                   # SNN-<konu>/: Faz 0 atılacak deneyler. Ürün kodu buradan import etmez
```

### 3.2 İsimler
| Öğe | Değer |
|---|---|
| Host daemon | `maya-hostd` |
| systemd user unit | `maya-hostd.service` |
| Host yapılandırma | `~/.config/maya/hostd.conf` (key=value) |
| EDID dosyası | `/lib/firmware/edid/maya-ideatabpro.bin`, repo'da `host/tools/edid/maya-ideatabpro.bin` |
| EDID monitör adı | `MAYA-IDEATAB` |
| udev kuralı | `70-maya-mirror.rules` |
| Android applicationId | `dev.mayamirror.client` |
| Android native lib | `libmayaclient.so` |
| Kotlin paket kökü | `dev.mayamirror.client` |
| Video portu / kontrol portu | `27183` / `27184` (host `127.0.0.1`'de dinler, `adb reverse tcp:P tcp:P`) |
| Seçilen DP konnektörü | **`DP-5`** (xrandr `DisplayPort-4`), S01/G1'de doğrulandı. `hostd.conf: connector=DP-5`. Aç = sysfs `status=on`, kapat = RandR `--off` + `status=off` (`detect` değil) |

### 3.3 Protokol (maya-proto v1, karar.md K-13)
- Little-endian. Başlık 24 bayt:

  | Alan | Tip | Açıklama |
  |---|---|---|
  | `type_len` | u32 | üst 8 bit: tip, alt 24 bit: payload uzunluğu (≤ 16 777 215) |
  | `seq` | u32 | |
  | `t_capture_us` | u64 | |
  | `flags` | u32 | |
  | `reserved` | u32 | 0 |

- Tipler: `HELLO=0x01`, `CONFIG=0x02`, `VIDEO_AU=0x10`, `CURSOR_SHAPE=0x20`, `CURSOR_POS=0x21`, `PING=0x30`, `PONG=0x31`, `REQUEST_IDR=0x40`, `STATS=0x41`, `BYE=0x7F`.
- Bayraklar: `KEYFRAME=1u<<0`, `CODEC_CONFIG=1u<<1`, `REFINEMENT=1u<<2`.
- `MAYA_PROTO_VERSION = 1`. Bilinmeyen tip atlanır (uzunluk kadar okunup geçilir), bağlantı kesilmez.
- Payload yapıları **S05'te tanımlandı** (`protocol/maya_proto.h`, `protocol/PROTOCOL.md`; tek doğru kaynak bu iki dosya). Boyutlar:
  - başlık 24, HELLO 188, CONFIG 20, CURSOR_SHAPE 12 + w·h·4, CURSOR_POS 16
  - PING 8, PONG 24, REQUEST_IDR 4, STATS 1064, BYE 4
- Ek alanlar ve kurallar (S05):
  - `MayaConfig.link_class` (0 USB 2, 1 USB 3; bilgi amaçlı)
  - `MAYA_BYE_REASON_{NORMAL=0, VERSION=1, INTERNAL=2}`
  - kısa HELLO/CONFIG → BYE INTERNAL + kapat
  - scratch'ten büyük bilinmeyen tipler atlanır
  - alıcı sayıları kırpar (`n_samples` ≤ 32, `n_refresh` ≤ 8, `n_codecs` ≤ 8)
  - imleç pikselleri bellekte B,G,R,A (Android'de swizzle gerekir)
- Kodlama API'si: `namespace maya::proto` (`encode_header`, `decode_header`, `write_payload`, `read_payload`, `StreamReassembler` + `write_area()/commit()`; `next()` beslemeler arasında boşaltılmalı). Sonraki oturumlar **sadece** bu tanımları kullanır.

### 3.4 Sabit değerler (karar.md'den aynen)
| Konu | Değer |
|---|---|
| Modlar (hepsi @60, CVT-RB) | **2944×1840 (varsayılan, DTD#1, 352.25 MHz)**, 2208×1380 (201.50 MHz), 1960×1224 (160.00 MHz), 1472×920 (92.50 MHz) |
| Codec | HEVC Main 8-bit 4:2:0. B=0, 1 referans, sonsuz GOP. IDR yalnızca oturum başı, mod değişimi ve `REQUEST_IDR` |
| SPS / VUI | SPS: `sps_max_num_reorder_pics[0]=0`, `sps_max_dec_pic_buffering_minus1[0]=1`, `sps_max_latency_increase_plus1[0]=0`. VUI: BT.709 (1/1/1), `video_full_range_flag=1` (**full range**, G8; S09'da GLES yolunda doğrulanır, değilse 0) |
| Boyut hizalaması | VCN4: coded = align(w,64) × align(h,16) (G11). 2208×1380→2240×1392, 1960×1224→1984×1232, 1472×920→1472×928. Kırpma host'un packed SPS conformance window'unda |
| Header yolu | Packed VPS+SPS+PPS (IDR) + **her karede packed slice header** (G11). Mesa SPS alanlarını ayrıştırıp yeniden yazar |
| VCN saati | Akış aktifken yükseltilir (G5: native 9.1 → 3.8 ms). Mekanizma S07'de (stable-pstate ioctl → sysfs manual vclk → yok) |
| Aynı içerikli kareler | Mutter X11 tam ekran hasarı yüzünden eDP hareketi DP-5 karesi üretir (G3). Kodlanıp gönderilir (117 B). GPU karo-farkı S13'te opsiyonel |
| DRM kartı | `card2` sabit yazılmaz. AMD (PCI vendor `0x1002`) kartı dinamik bulunur |
| Hız kontrolü | Host tarafı, VA CQP + kare başı QP (G12 başarısızsa VBR yedeği) |
| **Referans bağlantı** | **USB 2.0 (480 Mbps)**, kullanıcı kararı 2026-11-20. Tüm KPI'lar USB 2 profiliyle ölçülür. USB 3 profili otomatik ama doğrulanmamış |
| Ortalama hedef (USB 3, bonus) | `max(20, 40 × r)` Mbps, burada `r = (w·h)/(2944·1840)` |
| P-kare tavanı | USB 3: `max(125 KB, 250 KB × r)` · **USB 2: `max(48 KB, 96 KB × r)`** (G7 bağlantı profili, `link_class_from_speed`) |
| IDR / iyileştirme tavanı | USB 3: 2 MB / 1 MB · **USB 2: 384 KB / 192 KB** |
| Ortalama hedef (USB 2) | `max(10, 20 × r)` Mbps (USB 3 satırı yukarıda) |
| Muaf kareler | IDR ≤ 2 MB, iyileştirme karesi ≤ 1 MB |
| İyileştirme karesi | 150 ms durağanlık sonrası, QP 18–20 |
| Video yazma parçası | ≤ 64 KB (G7: adb'de etkisiz ama zararsız; tek `writev` + 64 KB sınırı korunur) |
| Taşıma | **adb reverse TCP (kesin, G7)**. AOA elendi (USB 2'de 9.6 MB/s, `f_accessory` kısıtları). USB 3 tekrarı opsiyonel (kablo varsa S13; 2026-12-13: kullanıcı USB 3 kablo alıyor → gelirse S13 [6b] yapılır, referans yine USB 2) |
| Uçuştaki kare | En fazla 1 (K-14) |
| Android | Cihaz Android 16 / API 36. `minSdk 34`, compile/target 36. Araçlar: AGP 9.5.0 (yerleşik Kotlin), Gradle 9.6.0, NDK 27.3.13750724, CMake 3.31.6, build-tools 36.1.0. Çözücü **`c2.mtk.hevc.decoder.lowlatency`** (yedek `c2.mtk.hevc.decoder`). `KEY_MAX_INPUT_SIZE = 2 MB`. `low-latency=1`, `vdec-lowlatency=1`, `KEY_OPERATING_RATE=Short.MAX_VALUE` (yoksa `KEY_PRIORITY=0`) — asıl etki operating-rate'te (G6). `color-range` FULL. adb yalnızca `~/Android/Sdk/platform-tools/adb` (37.0.1) |
| Panel | 120 Hz tercih, yoksa 60 Hz (K-18) |
| Zoom | 1×–6× |
| KPI | karar.md §5 (tek bağlayıcı tablo) |

---

## 4. Oturum Ayrıntıları

Her oturumun `.txt` dosyası bu bölümün genişletilmiş, kopyala-yapıştır hazır halidir. Burada amaç, kapsam ve çıkış ölçütleri özetlenir.

### S01 — Altyapı + Sanal Ekran Fizibilitesi (M0a: G1, G2)
- **Yap:**
  - `git init`, `.gitignore`, `README.md`, ilk commit
  - `spikes/`, `docs/olcumler/` dizinleri
  - Araç kurulumu (`edid-decode`, `libdrm-tests` → `modetest`; onaylı)
  - **EDID üretici** `host/tools/edid/gen_edid.py`: Python stdlib, TDD + pytest. Ayrıca `edid-decode` ile doğrulama.
  - G2 konnektör ↔ fiziksel port eşlemesi
  - G1 çalışma zamanı yolu: `edid_firmware` parametresi + `status=on`
  - Başarısızsa açılış yolu: GRUB + initramfs (onaylı, reboot)
  - vblank ölçüm spike'ı `spikes/S01-vblank/` (C, `drmWaitVBlank`, 600 vblank)
  - GNOME Ekranlar kontrolü
- **Yapma:** host daemon, yakalama, kodlama, Android.
- **Çıkış ölçütü:**
  - `docs/olcumler/G1-sanal-ekran.md` ve `G2-konnektor-eslemesi.md` yazıldı
  - EDID `.bin` commit'lendi, `edid-decode` hatasız
  - Seçilen DP-N ve çalışan yol (çalışma zamanı / açılış) K-01'e işlendi
  - Oturum sonunda sanal çıkış **kapalı** bırakıldı
- **Başarısızlık:** G1 tamamen başarısızsa S02'ye geçilmez. Kullanıcıya donanım EDID dummy plug önerilir (K-01 yedek 2).

### S02 — Yakalama ve Kodlama Fizibilitesi (M0b: G3, G4, G5, G11, G12, G13)
- **Yap:**
  - `libva-dev`, `vainfo` kurulumu (onaylı)
  - `spikes/S02-*`: GetFB2 ile FB boyutu, modifier ve FB_ID davranışı (G3)
  - `ffmpeg kmsgrab → hevc_vaapi` testi, CPU ölçümü (G4)
  - 4 mod × HEVC/AV1 için kare başı encode süresi (G5)
  - packed SPS/VUI testi, `trace_headers` ile çıktıda VUI kontrolü (G11)
  - CQP kare başı QP ve MaxFrameSize testi (G12)
  - eDP 144/60 Hz × kaydırma testinde FB_ID aralık dağılımı (G13)
  - S03 için test akışları: 4 mod, HEVC + AV1 + H.264, karar parametreleriyle `docs/olcumler/test-akislari/` altına (`.gitignore`'da, büyük dosya)
- **Yapma:** ürün kodu, Android.
- **Çıkış ölçütü:**
  - 6 ölçüm belgesi yazıldı
  - K-04 (import yolu: VA doğrudan / EGL yedek), K-10 (CQP / VBR), K-23 varsayılanı ve SPS yolu (packed / rewrite) karar.md'de kesinleşti

### S03 — Tablet Fizibilitesi (M0c: G6, G8, G9, G10)
- **Yap:**
  - Android SDK cmdline-tools + platform + build-tools + NDK r27 LTS kurulumu, `~/Android/Sdk` altına (sudo'suz)
  - Tablette USB hata ayıklama ve adb yetkilendirmesi
  - **Probe uygulaması** `spikes/S03-probe-app/` (Kotlin):
    - MediaCodecList yetenekleri: 4 mod × 3 codec × `areSizeAndRateSupported` + PerformancePoints
    - `FEATURE_LowLatency`, `getSupportedVendorParameters()`
    - Ekran modları (120 Hz var mı)
    - Test akışlarıyla kare başı decode gecikmesi: low-latency anahtarları açık ve kapalı
    - Renk aralığı test deseni (G8)
    - Conformance window kırpma (G10)
    - `preferredDisplayModeId` ile 120 Hz seçimi ve `Display.getMode()` doğrulaması, `setFrameRate(60)` ipucunun etkisi (G9)
- **Yapma:** ürün Android uygulaması.
- **Çıkış ölçütü:**
  - G6, G8, G9 ve G10 belgeleri yazıldı
  - Codec kesinleşti (HEVC / AV1), renk aralığı, panel hızı ve varsayılan mod tavanı karar.md'ye işlendi
  - Tablet modeli ve Android sürümü ilerleme.md'ye yazıldı

### S04 — Taşıma Fizibilitesi + Faz 0 Kapanışı (M0d: G7)
- **Yap:**
  - `spikes/S04-transport/`: host C++ benchmark gönderici, Android alıcı (probe uygulamasına ekle veya ayrı spike)
  - `adb reverse`: 250 KB / 1 MB / 2 MB burst p50/p99, verim, 2 MB IDR sırasında kontrol soketinde imleç gecikmesi (64 KB parçalı ve parçasız)
  - AOA spike: `libusb-1.0-0-dev` (onaylı), accessory moduna geçiş, aynı ölçümler
  - Karşılaştırma: karar.md K-12'deki **tek seçim ölçütü**. (Sonuç: adb birincil, AOA elendi.)
  - **Faz 0 kapanışı:** karar.md §6 tablosuna "Sonuç" sütunu eklenir. Tüm [FAZ-0 TESTİ] etiketleri [DOĞRULANDI] veya [YEDEK SEÇİLDİ] olur. §13'e kayıt düşülür. Bu planın §3 değerleri gerekirse güncellenir.
- **Yapma:** ürün kodu.
- **Çıkış ölçütü:**
  - G7 belgesi yazıldı, K-12 kesinleşti (adb birincil, AOA elendi)
  - M0 ✅
  - S15'in yapılıp yapılmayacağına karar verildi

### S05 — Protokol + Host İskeleti (M1a)
- **Yap:**
  - Gerekli `-dev` paketleri: `libva-dev libxcb1-dev libxcb-randr0-dev libxcb-xfixes0-dev libxcb-damage0-dev libxcb-xinput-dev libudev-dev pkg-config`
  - `protocol/maya_proto.h`, `maya_proto_codec.hpp`, `PROTOCOL.md`. TDD: header round-trip, 24 bayt `static_assert`, büyük payload sınırı, bilinmeyen tip atlama, kısmi okuma (stream reassembly)
  - `host/` CMake iskeleti: `maya_core`, `maya_tests`, `-Wall -Wextra -Werror`, ASan/UBSan debug preset, `CMakePresets.json`
  - `src/common/`: log, clock, `unique_fd`, config parser (TDD)
  - `tools/testsend` (kayıtlı `.hevc` dosyasını protokolle 60 fps gönderir)
  - `tools/testrecv` (alır, başlıkları doğrular, AU'ları `.hevc`'ye yazar)
  - `.clang-format`
- **Yapma:** DRM/VA/X kodu (sadece arayüz başlıkları).
- **Çıkış ölçütü:**
  - `cmake --preset debug && cmake --build --preset debug && ctest --preset debug` yeşil
  - `testsend → testrecv` localhost'ta bit-bit aynı dosya üretiyor

### S06 — Host: Sanal Çıkış + Yakalama + Kare Saati (M1b: K-01 çalışma zamanı, K-04, K-05)
- **Yap:**
  - `VirtualOutput`: S01'de kanıtlanan yol ile `enable()` / `disable()`, TearFree özelliğini xcb-randr ile ayarlar, RandR mod listesini okur
  - `KmsPlaneCapture`: DP-N CRTC → birincil plane → `GetFB2` → `PrimeHandleToFD`, `fb_id` önbelleği, GEM handle kapatma, SRC kırpma bilgisi
  - `FramePacer`: Boşta (XDamage bekle) ↔ Aktif (vblank + FB_ID) durum makinesi, 150 ms iyileştirme tetikleyici, "gönderici meşgul" geri basınç girişi. Saf durum makinesi TDD ile, sahte saat ve olaylarla test edilir.
  - Entegrasyon testi `capture_smoke`: 300 kare yakalar, FB_ID değişim istatistiği basar
  - `setcap` (onaylı) ile çalıştırma betiği `host/scripts/dev-setcap.sh`
- **Yapma:** VA/encode, ağ.
- **Çıkış ölçütü:**
  - Birim testleri yeşil
  - `capture_smoke` gerçek DP-N'de çalışıyor: durağan ekranda 0 uyanış, kaydırmada ~60 FB/s
  - fd ve GEM sızıntısı yok (1000 kare sonrası `ls /proc/PID/fd | wc -l` sabit)

### S07 — Host: Renk + Kodlama + Hız Kontrolü (M1c: K-07…K-10)
- **Yap:**
  - `VaContext` (`DrmDevice::render_node_path()`)
  - `VaImporter`: dmabuf → VASurface önbelleği. DRM_PRIME_2 (G4).
  - `VaVpp`: RGB→NV12, BT.709 full range (`VA_SOURCE_RANGE_FULL`)
  - `HevcEncoder`:
    - Low-delay P, B=0, sonsuz GOP
    - `request_idr()`, kare başı QP (CQP)
    - MaxFrameSize yalnızca VBR yedeğinde (G12 CQP'yi doğrulamadıysa)
    - packed VPS/SPS/PPS + her karede packed slice header (`HevcHeaderWriter`, G11)
    - VCN saat yükseltme `ClockBoost` (G5)
  - `RateController`: saf algoritma, TDD. Hedef/tavan formülleri §3.4. IDR ve iyileştirme muafiyeti. QP sınırları.
  - `BitWriter` / `HevcHeaderWriter` / SPS ayrıştırıcı (doğrulayıcı): TDD. Yazılan SPS geri ayrıştırılır, DPB, VUI ve kırpma alanları doğrulanır.
  - Entegrasyon testi `encode_smoke`: yakala → kodla → `.hevc` dosyası
  - `ffprobe -show_frames` ve `trace_headers` ile doğrulama: B-kare yok, VUI doğru, P-kare tavanı aşılmıyor
  - Kare başı süre logu
- **Yapma:** ağ, Android.
- **Çıkış ölçütü:**
  - Birim testleri yeşil
  - `encode_smoke` native'de kare başı (import + VPP + encode) p95 ≤ 8 ms, 2× modda ≤ 3 ms
  - CPU < %5
  - Çıktı dosyası ffplay ile hatasız oynuyor

### S08 — Host: Taşıma + Kontrol + İmleç (M1d + M2 host: K-06, K-12…K-14, K-22 host)
- **Yap:**
  - `AdbClient`: adb server protokolü (`host:version`, `host:devices-l`, `host:track-devices`, `host:transport:<s>` ardından `reverse:forward:tcp:P;tcp:P`, `reverse:killforward-all`). TDD, sahte adb server ile.
  - `StreamServer`: `127.0.0.1:27183/27184`, `TCP_NODELAY`, küçük `SO_SNDBUF`
  - `VideoSender`: ≤64 KB parçalı yazma, "meşgul" sinyali → FramePacer
  - `ControlChannel`: HELLO / CONFIG / PING / PONG / STATS / REQUEST_IDR / BYE, saat ofseti (NTP tarzı)
  - `CursorTracker`: XFixes şekil + XI2 raw motion, ≤120 Hz birleştirme, DP-N koordinatına ve kodlanan çözünürlüğe dönüşüm, görünürlük
  - `Session` + `main.cpp`: bileşenleri bağlar. `maya-hostd --foreground --connector DP-N`.
  - Testler: protokol akışı (`testrecv` ile), geri basınç testi (yavaş alıcı → gecikme artmıyor, fps düşüyor), imleç koordinat dönüşümü (TDD)
- **Yapma:** udev/systemd otomasyonu (S11), Android.
- **Çıkış ölçütü:**
  - `maya-hostd` + `testrecv` (localhost) ile 10 dakika kesintisiz akış
  - `adb reverse` kurulumu gerçek tablete karşı çalışıyor (`adb reverse --list` ile doğrulama)
  - Testler yeşil

### S09 — Android İstemci Çekirdeği (M1e + M2 istemci: K-15…K-18)
- **Yap:**
  - `android/` Gradle projesi (wrapper, AGP 9.5.0, Gradle 9.6.0, NDK 27.3.13750724, Kotlin, NDK CMake). Ortak `protocol/` başlığı CMake `include_directories` ile kullanılır.
  - Kotlin:
    - `MainActivity`: tam ekran immersive, ekranı açık tut, yatay, SurfaceView
    - `DiagnosticsActivity`: S03 probe mantığı taşınır
    - `NativeBridge` (JNI)
  - C++:
    - `net_reader`: 2 soket, yeniden bağlanma
    - `decoder`: AMediaCodec async, karar anahtarları, CSD, flush + `REQUEST_IDR`
    - `renderer`: EGL, AImageReader(PRIVATE, GPU_SAMPLED) → AHardwareBuffer → EGLImage → OES; 1:1 shader + imleç sprite; `ANativeWindow_setFrameRate(60, FIXED_SOURCE)` ipucu
    - Kotlin tarafında `preferredDisplayModeId` ile 120 Hz mod seçimi (K-18), yoksa 60 Hz
    - `control_client`: HELLO yetenekleri, PONG, STATS
    - `perf_hint`: APerformanceHint
  - Testler:
    - JVM birim testleri (Kotlin yardımcıları)
    - Native protokol testleri host'ta (S05 testleri ile ortak)
    - Instrumented test: paketlenmiş kısa test akışını decode eder, kare sayısını doğrular
  - Elle test: `maya-testsend` + `adb reverse` → tablette görüntü
- **Yapma:** zoom/ölçek filtreleri (S12), ayarlar ekranı (S12).
- **Çıkış ölçütü:**
  - `./gradlew assembleDebug testDebugUnitTest connectedDebugAndroidTest` yeşil
  - `testsend` ile tablette 60 fps görüntü, decode → swap p95 ≤ 10 ms (overlay'de)

### S10 — Uçtan Uca Entegrasyon + İlk KPI (M1 + M2 kapanışı, K-22)
- **Yap:**
  - `maya-hostd` + gerçek uygulama E2E
  - Kare başı zaman damgaları, saat senkronu, host'ta STATS logu (`~/.local/state/maya/stats-*.csv`), tablette fps/gecikme overlay'i (ayarla açılır)
  - Ölçüm betiği `host/scripts/kpi_run.sh`: senaryolar boşta / metin yazma / kaydırma / video. Çıktı: CSV + özet.
  - KPI-r1 ölçümü, darboğaz analizi, düzeltmeler (alt ajanlarla)
  - Durağan ekranda 0 video trafiği ve 0 vblank uyanışı doğrulaması
  - dGPU D3cold kontrolü (`/sys/bus/pci/devices/0000:01:00.0/power_state`)
- **Yapma:** otomasyon, zoom.
- **Çıkış ölçütü:**
  - `docs/olcumler/KPI-r1.md` yazıldı
  - §5 KPI'larının en az "kare hızı, CPU, dGPU, boşta trafik" satırları karşılandı
  - Gecikme hedefi karşılanmadıysa nedeni ve S13 aksiyon listesi yazıldı

### S11 — Yaşam Döngüsü Otomasyonu (M3: K-20, K-21, K-23)
- **Yap:**
  - `70-maya-mirror.rules`: Lenovo VID `17ef` için bildirim. DP-N `status` dosyası yetkisi (udev `GROUP`/`MODE` ya da polkit; daha sade olan seçilir ve karar.md'ye yazılır).
  - `hostd` libudev monitörü + `host:track-devices`
  - Bağlanınca: reverse → `am start -n dev.mayamirror.client/.MainActivity` → HELLO → çıkışı aç → TearFree → CONFIG + IDR
  - Ayrılınca / 5 sn yanıtsız: çıkışı kapat, reverse'ü temizle
  - Mod değişimi (RandR olayı) → encoder yeniden kur → CONFIG + IDR → istemcide codec yeniden yapılandırma
  - İlk bağlanışta konum: eDP'nin sağı
  - İlk açılışta yazılan varsayılan mod (VirtualOutput / EDID tercih edilen) S12 varsayılan mod kararını izler (EDID tercih edilen mod değişebilir, `gen_edid.py`). Bkz. karar.md K-02/K-03, kullanıcı geri bildirimi 2026-11-26.
  - `maya-hostd.service` (systemd user, `Restart=on-failure`)
  - K-23 seçeneği (`hostd.conf: lock_edp_60hz=false`)
- **Yapma:** paketleme (S14), zoom.
- **Çıkış ölçütü:**
  - 20 tak/çıkar döngüsü betiği hatasız; her seferinde monitör geliyor ve gidiyor, pencereler eDP'ye dönüyor
  - 4 mod arasında geçiş akışı kesmeden çalışıyor (≤1 s kesinti)
  - Servis oturum açılışında otomatik başlıyor

### S12 — Büyütme (M4: K-02, K-03, K-19)
- **Yap:**
  - EDID'deki 4 modun GNOME'da görünmesi ve seçilmesi
  - Varsayılan mod kararı (native vs 2208×1380 %133 vs yeni 2352×1472 %125; EDID'e mod ekleme dahil): kullanıcı ile gerçek masaüstü metninde A/B okunabilirlik testi + gecikme/bant ölçümü. Sonuç karar.md K-02/K-03 + §13'e yazılır. (Kullanıcı geri bildirimi 2026-11-26: native %100 küçük, %200 büyük, hedef %125–133, %150 fazla.)
  - İstemci ölçekleyici: tam 2× → tamsayı nearest, kesirli → Catmull-Rom + hafif keskinleştirme, native → 1:1. Seçim CONFIG'deki kodlanan/panel oranına göre otomatik.
  - Pinch-zoom 1×–6×, iki parmak pan, çift dokunuş sıfırlama, "imleci takip et" (kenar bölgesi %15, yumuşak kaydırma)
  - Ayarlar ekranı: overlay, 60/120 Hz, imleci takip et, filtre ayarı
  - Viewport/dönüşüm matematiği saf C++ fonksiyonları olarak TDD ile yazılır
  - Görsel test: test deseni + `adb exec-out screencap` karşılaştırması
- **Yapma:** host tarafında ölçek kodu (gereksiz, K-03).
- **Çıkış ölçütü:**
  - 2× modda tablet ile laptop arasında fiziksel boyut eşleşmesi (cetvelle ±%5)
  - Zoom 6×'te 60 fps ve +≤2 ms render
  - Testler yeşil

### S13 — Sağlamlaştırma + Performans (M5a)
- **Yap:**
  - Hata enjeksiyonu ve kurtarma:
    - adb server öldürme
    - IDR ortasında kablo çekme
    - uygulamayı arka plana alma
    - tablet ekranını kapatma
    - çözücü hatası (bozuk AU enjeksiyonu)
    - GNOME oturum kapat/aç
    - laptop suspend/resume (bağlıyken ve bağlı değilken)
    - Referans USB 2.0 bağlantı: ağır hareketli içerikte gecikme büyümüyor, QP yükselip iyileştirme karesiyle toparlanıyor
  - 8 saat dayanıklılık testi (`SOAK-8h.md`): bellek, fd, GEM, sıcaklık, kare kaybı
  - Güç: dGPU D3cold, host CPU, laptop pil tüketim farkı
  - Metin kalitesi ayarı: RC parametreleri, iyileştirme karesi QP'si, test deseni (ince yazı, renkli metin)
  - KPI-r2 (S12'de seçilen varsayılan mod dahil; native ile birlikte ölçülür)
- **Yapma:** yeni özellik.
- **Çıkış ölçütü:**
  - Tüm senaryolar ≤ 3 s içinde kendiliğinden toparlanıyor
  - 8 saatte sızıntı yok
  - `KPI-r2.md`'de §5 KPI'larının hepsi karşılanıyor ya da sapma gerekçesiyle kullanıcıya onaylatıldı

### S14 — Paketleme + Belgeler + v1.0 (M5b)
- **Yap:**
  - `.deb` (CPack veya `dpkg-deb`) içeriği:
    - `/usr/bin/maya-hostd` (postinst `setcap`)
    - udev kuralı
    - systemd user unit
    - EDID firmware + initramfs hook
    - `maya-setup` yardımcı betiği: kernel parametresini onaylı ekler/kaldırır, `--uninstall` geri alma
  - APK release (yerel imza anahtarı repo'ya **girmez**)
  - Belgeler: `docs/KURULUM.md`, `KULLANIM.md`, `SORUN-GIDERME.md`. Herhangi bir veri kablosu yeterli (USB 3 opsiyonel iyileştirme), USB hata ayıklama adımları, Secure Boot notları.
  - **Temiz kurulum testi:** her şeyi kaldır → belgeyi adım adım izle → çalışıyor
  - Final kabul listesi (§5 ve `karar.md` §1)
  - `git tag v1.0.0`
- **Çıkış ölçütü:**
  - Temiz kurulum belgesiyle 15 dakikada çalışıyor
  - Kabul listesi tam
  - Etiket atıldı

### S15 (koşullu) — Opsiyonel İyileştirmeler (M6)
- **S04 kapsam kararı:**
  - AOA arka ucu ⏭: USB 2'de adb'den 2.5 kat yavaş, `f_accessory` kısıtları var (G7). USB 3 tekrarı (S13) aksini gösterirse yeniden açılır.
  - AV1 ⏭: çözmede kazanç ≈0, kodlamada ≈0.6 ms (G5/G6).
  - **Yalnızca doğrudan SurfaceView geçiş modu (K-17)** kalır, o da S09/S10'da GLES geçişinin ≥ 1 kare gecikme eklediği ölçülürse.
- Her biri ayrı bir özellik bayrağı arkasında A/B ölçümüyle yapılır.

---

## 5. Global Kısıtlar (her görev için geçerli)
- Ürün kodunda yasaklar: CPU piksel kopyası, NVENC/dGPU, debugfs, DKMS, FFmpeg/GStreamer bağımlılığı, kodlanmış P-kare atma (CLAUDE.md).
- Tabletten PC'ye **girdi gönderilmez**. Yalnızca K-13 kontrol mesajları gider.
- Host: C++20, GCC 13.3 (birincil) / Clang 18, CMake ≥ 3.28, Ninja, GoogleTest 1.14, `-Wall -Wextra -Werror`.
- Araç betikleri: Python 3.12 stdlib + pytest.
- Android: `minSdk 34`, Kotlin, NDK r27 LTS, C++20, Gradle wrapper.
- Sıcak yolda (yakala → kodla → gönder, ağ → çözücü → render) kare başı heap tahsisi yok.
- Kod, yorumlar ve commit mesajları İngilizce. Belgeler ve kullanıcı iletişimi Türkçe.
- Sistem değişikliği = kullanıcı onayı + geri alma adımı.
- Her ölçüm `docs/olcumler/` altında: tarih, donanım, komut, ham sayılar, sonuç.

## 6. İnceleme Odağı (testlerin kaçırabileceği, kullanıcıyı en çok etkileyecek durumlar)
1. **Akış sırasında kablo çekilip yeniden takılması:** monitör kaybolur, pencereler eDP'ye döner, yeniden takınca kendiliğinden geri gelir. Test sahibi S11 (20 döngü betiği) ve S13 (IDR ortasında çekme).
2. **Laptop suspend/resume:** zorlanmış konnektör ve oturum geri gelir, hayalet monitör kalmaz. Test sahibi S13.
3. **GNOME'dan akış sırasında mod değişimi:** uygulama yeniden başlamadan ≤1 s'de yeni çözünürlük. Test sahibi S11.
4. **USB 2.0 (referans) ve daha yavaş bağlantılar:** gecikme büyümez, gerekirse fps düşer. USB 2 bilgi notu gösterilir. Test sahibi S08 (geri basınç testi), S10 ve S13.
5. **Yetkisiz adb / USB hata ayıklama kapalı:** daemon çökmez, masaüstü bildirimi ve log ile net mesaj verir, monitör açılmaz. Test sahibi S11.

## 7. Kilometre Taşları
| Taş | Oturumlar | Bitiş ölçütü |
|---|---|---|
| M0 Fizibilite | S01–S04 | G1–G13 sonuçlandı, karar.md kesinleşti |
| M1 Uçtan uca iskelet | S05–S10 | Tablette canlı masaüstü, 60 fps, gecikme ölçümü |
| M2 Hasar odaklı akış + geri basınç + imleç | S06, S08, S09, S10 | Boşta ~0 trafik, imleç bağımsız |
| M3 Otomasyon | S11 | Tak → gelir, çek → gider |
| M4 Büyütme | S12 | 4 mod + zoom + imleci takip |
| M5 Sağlamlaştırma + paket | S13, S14 | KPI'lar, 8 saat testi, temiz kurulum, v1.0.0 |
| M6 Opsiyonel | S15 | Ölçümle kanıtlanmış kazanç |
