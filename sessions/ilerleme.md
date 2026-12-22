# maya_mirror — İlerleme Kaydı (ilerleme.md)

> Her oturumun **başında** okunur, **sonunda** güncellenir. "Nerede kaldık" bilgisinin tek kaynağıdır.
> Durum değerleri: ⏳ BEKLİYOR · 🔄 DEVAM EDİYOR · ⏸ REBOOT BEKLİYOR · ✅ TAMAMLANDI · ⛔ BLOKE · ⏭ ATLANDI (koşullu)

## Durum Tablosu

| Oturum | Başlık | Durum | Tarih | Çıkış ölçütleri | Not |
|---|---|---|---|---|---|
| Faz 1 | Mimari kararlar (karar.md) + plan | ✅ | 2026-11-19 | karar.md, CLAUDE.md, sessions/ | Ön oturum |
| S01 | Altyapı + sanal ekran fizibilitesi (G1, G2) | ✅ | 2026-11-19 | 8/8 | G1 GEÇTİ (Yol A, reboot yok). DP-5 |
| S02 | Yakalama/kodlama fizibilitesi (G3, G4, G5, G11, G12, G13) | ✅ | 2026-11-19 | 7/7 | 6 kapı GEÇTİ (G3/G5 koşullu). Mutter tam ekran hasarı ve VCN saat bulguları |
| S03 | Tablet fizibilitesi (G6, G8, G9, G10) | ✅ | 2026-11-19 | 6/6 | 4 kapı GEÇTİ (G6 koşullu: decode ≈10/13 ms). HEVC + .lowlatency, full range, 120 Hz |
| S04 | Taşıma fizibilitesi (G7) + Faz 0 kapanışı | ✅ | 2026-11-19 | 7/7 | **M0 ✅.** USB 2.0'da ölçüldü: adb birincil, AOA elendi, USB 2 RC profili. USB 3 tekrarı S13 |
| S05 | Protokol + host iskeleti | ✅ | 2026-11-20 | 6/6 | maya-proto v1, host iskeleti, testsend/testrecv. 68/68 test (debug ASan/UBSan + release) |
| S06 | Host: sanal çıkış + yakalama + kare saati | ✅ | 2026-11-26 | 5/5 | hw 7/7: boşta 0 uyanış, kaydırma 59.91 FB/s, fb_unique 2, sızıntı yok. 138 birim test |
| S07 | Host: renk + kodlama + hız kontrolü | ✅ | 2026-12-03 | 5/5 | native p95 3.78 ms (MIN_SCLK), 1472×920 1.34 ms, CPU %1.26. verify_stream 5/5. 217 birim test. K-08 PEAK→MIN_SCLK |
| S08 | Host: taşıma + kontrol + imleç | 🔄 | 2026-12-13 | 10/12 görev | T1–T10 ✅ (353 birim test). T11 hw: ilk uçtan uca akış 532 kare/9 s p50 3.4 ms; **açık:** DP-5 vblank aralıklı başlamıyor + GNOME olayı ([bulgular](../docs/olcumler/S08-hw-bulgular.md)). T12 ⏳ |
| S09 | Android istemci çekirdeği | ✅ | 2026-11-26 | 11/11 | 60 s: 60.5 fps, drop 0, render_us p95 ≤7.7 ms, decode 10.9/13.9 ms, 120 Hz. G8 GLES ✅ (K-07 full), G10 ✅, recovery enjeksiyonla ✅. c2.mtk `onOutput` içinde release kilitleniyor → işçide. Testler 72+72+4 |
| S10 | Uçtan uca entegrasyon + KPI-r1 | ⏳ | | | |
| S11 | Yaşam döngüsü otomasyonu | ⏳ | | | |
| S12 | Büyütme | ⏳ | | | |
| S13 | Sağlamlaştırma + performans + KPI-r2 | ⏳ | | | |
| S14 | Paketleme + belgeler + v1.0.0 | ⏳ | | | |
| S15 | (Koşullu) Opsiyonel iyileştirmeler | ⏳ | | | S04 kararı: yalnızca SurfaceView geçiş modu (S09/S10 ölçümüne bağlı). AOA ⏭, AV1 ⏭ |

## Kalıcı Bilgiler (oturumlar doldurur)

| Anahtar | Değer | Hangi oturum yazdı |
|---|---|---|
| AMD DRM kartı (şu anki numara) | card2 (Faz 1 gözlemi; kodda dinamik bulunur) | Faz 1 |
| Seçilen sanal konnektör (DRM adı / xrandr adı) | **DP-5 / DisplayPort-4** (bu açılışta CRTC 368, index 1) | S01 |
| Sanal çıkış etkinleştirme yolu (çalışma zamanı / açılış) | **Çalışma zamanı (Yol A):** firmware + `edid_firmware` param + `status=on`. Kapatma: RandR `--off` + `status=off` (**`detect` değil**) | S01 |
| Eklenen kernel parametreleri ve geri alma | **Yok.** `edid_firmware` çalışma zamanında yazılıyor ve reboot'ta sıfırlanıyor. Kalıcılık S11'de (`maya-edid.service` önerisi) | S01 |
| Scanout FB formatı / modifier | TearFree on: XR24, 2944×1840, `0x0200000010401b04` (GFX11 TILE 27, **DCC yok**, 1 düzlem, pitch 11776), 2 buffer. TearFree off/auto: ortak 4864×1840, 3 düzlem DCC (desteklenmez) | S02 |
| VA import yolu (DRM_PRIME_2 / EGL) | **DRM_PRIME_2 doğrudan** (descriptor.fourcc = VA_FOURCC_BGRX + PixelFormat özniteliği). EGL gereksiz | S02 |
| SPS yolu (packed / rewrite) | **Packed VPS/SPS/PPS + her karede packed slice header** (Mesa slice header olmadan hiç header yazmıyor). Rewrite yok. Hizalama 64×16 | S02 |
| Hız kontrolü yolu (CQP / VBR) | **CQP + host RC** (kare başı QP doğrulandı). VBR yedeği ince ayarsız | S02 |
| Tablet modeli / Android sürümü / SoC | Lenovo Idea Tab Pro **TB373FU** / **Android 16 (API 36)** / mt6897 (MT8792, Dimensity 8300 ailesi). Build ZUI 17.5.10.107. adb seri `HA2A6G5W` | Faz 1, S03 |
| Tablet HEVC çözücü adı | **`c2.mtk.hevc.decoder.lowlatency`** (yedek `c2.mtk.hevc.decoder`). Anahtarlar: low-latency, vdec-lowlatency, operating-rate=32767 | S03 |
| Codec (HEVC / AV1) | **HEVC** (kesin; AV1 kazancı yok, H.264 ≈2× bit) | S03 |
| Renk aralığı | **full** (SurfaceView ve **GLES yolu doğrulandı**, S09). VUI bayrağı belirleyici, CONFIG ipucu etkisiz | S03, S09 |
| Panel modu (120 / 60 Hz) | **120 Hz** (`preferredDisplayModeId`; Display id 2 / SF hwcId 1). Yalnız `setFrameRate(60)` → 60 Hz | S03 |
| Taşıma (adb / AOA) | **adb reverse TCP (kesin)**. USB 2.0'da adb 24.7 MB/s, AOA 9.6 MB/s | S04 |
| USB bağlantısı | **USB 2.0 (480 Mbps) = REFERANS** (kullanıcı kararı 2026-11-20: ürün USB 3 olmadan final olacak, GitHub topluluğu için). Tablet laptopun USB-A portunda (bus 1). KPI'lar USB 2 profiliyle ölçülür; USB 3 otomatik ama doğrulanmamış bonus | S04, 2026-11-20 |
| RC bağlantı profili | USB 2: P ≤ max(48, 96·r) KB, IDR ≤ 384 KB, iyileştirme ≤ 192 KB, hedef max(10, 20·r) Mbps. USB 3: P ≤ max(125, 250·r) KB, IDR 2 MB, iyileştirme 1 MB, max(20, 40·r) Mbps | S04 |
| Android SDK / NDK / AGP sürümleri | `~/Android/Sdk`: cmdline-tools 23.0, platform-tools 37.0.1, platforms;android-36, build-tools 36.1.0, NDK 27.3.13750724, CMake 3.31.6. AGP 9.5.0 (yerleşik Kotlin), Gradle 9.6.0 (wrapper), JDK 21. adb yalnız SDK yolundan. `.bashrc`'ye dokunulmadı (kullanıcı kararı) | S03 |
| VCN encode süresi / saat | S02: native p95 9.18 ms (DPM auto) / 4.12 ms (vclk 2400). **S07 ölçümü (MIN_SCLK boost, relwithdebinfo):** native p95 3.78 ms, 1472×920 1.34, 2208×1380 2.61, 1960×1224 2.14; CPU %1.26. Boost yok: native 9.26 ms. Mekanizma: render node `stable_pstate` **MIN_SCLK** (yedek STANDARD), yardımcı iş parçacığında (ioctl 10–16 ms), boşta 2 s histerezis. PEAK reddedildi (CPU %6.27, 35–40 W) | S02, S07 |
| Kodlama API'si (S07) | `EncodePipeline`: `on_frame` → `to_nv12` → `next_qp` → `encode` → `on_encoded`, hepsi yakalama iş parçacığında. `EncodedFrame` span'ı yalnızca callback süresince geçerli. IDR iş parçacıkları arası **yalnızca `FrameLoop::request_idr()`** ile (encoder/pipeline'a doğrudan değil). `set_on_error` hook'u mevcut | S07 |
| AMD render node | **renderD129** (şu an; renderD128 = NVIDIA). Kodda dinamik bulunur | S07 |
| Yakalama API'si (S06) | `DrmDevice::open_amd_with_connector("DP-5")` → `resolve()` (yalnızca çıkış **açıldıktan sonra**) → `KmsPlaneCapture` → `FrameLoop` (epoll: XDamage + vblank + eventfd). `on_frame` dmabuf fd'si yalnızca çağrı süresince geçerli; TearFree buffer ~2 flip sonra yeniden yazılır | S06 |
| Geliştirme yetkileri (S06) | Kullanıcı `video` grubunda (geri alma `sudo gpasswd -d $USER video`). udev taslak kuralı `/etc/udev/rules.d/70-maya-mirror.rules` (geri alma: `sudo rm` + `udevadm control --reload`). hw ikilileri: `host/scripts/dev-setcap.sh host/build/debug/tests/hw` (her derlemede tekrar). hw testleri `ctest --preset debug-hw`, `sg video -c` ile ve **durağan masaüstünde** | S06 |
| Kurulan apt paketleri | S01: `edid-decode`, `libdrm-tests` (modetest), `drm-info`. S02: `libva-dev`, `vainfo`, `xdotool`. S05: `libxcb-randr0-dev`, `libxcb-xfixes0-dev`, `libxcb-damage0-dev`, `libxcb-xinput-dev`. S06: `shellcheck` | Her oturum |
| Android istemci yolu (S09) | soket (adb reverse) → AMediaCodec async (`c2.mtk.hevc.decoder.lowlatency`) → AImageReader PRIVATE/GPU_SAMPLED, maxImages 4 → EGLImage → OES → SurfaceView. Mali-G615. **`releaseOutputBuffer` decoder işçi iş parçacığında** (NDK `onOutput` içinde çağrılırsa c2.mtk kilitlenir). `t_decoded` = callback zamanı | S09 |
| Tablet ölçümleri (S09, 60 s) | 60.5 fps, drop 0, 3641 kare. render_us (decode→swap) p95 medyan 6.3 / max 7.7 ms. decode p50/p95 10.9/13.9 ms. recv_swap p95 ≈19.9 ms. SF 120 Hz. PONG rtt p50 2.25 ms. Kısa koşu: decode ≈9, render ≈2.5 ms (DVFS/ısı, S13). Heap 29.2–29.4 MB | S09 |

## Oturum Kayıtları

<!-- Her oturum sonunda aşağıdaki şablonu kopyalayıp doldurun. En yeni kayıt en üste. -->

<!--
### SNN — <başlık> — <tarih> — <durum>
**Yapılanlar:**
-
**Kanıt (komut → sonuç):**
-
**Ölçüm özetleri:** (docs/olcumler/… bağlantıları)
-
**karar.md değişiklikleri:** (K-xx, §13 satırı)
-
**Yapılamayanlar / nedenleri:**
-
**Açık sorunlar / riskler:**
-
**Sistemde bırakılan değişiklikler + geri alma:**
-
**Bir sonraki oturuma notlar:**
-
-->

### S08 — Host: taşıma + kontrol + imleç + daemon — 2026-12-13 — 🔄 (devam ediyor)

**Plan:** `docs/superpowers/plans/2026-12-03-s08-tasima-kontrol-imlec.md` (12 görev). SDD defteri: `.superpowers/sdd/2026-12-03-s08-tasima-kontrol-imlec/progress.md` (git dışı).

**Biten görevler (kodlandı + incelendi + düzeltildi):**
- T1 AdbClient (sahte adb sunucusu testleri), T2 StreamServer, T3 VideoSender (K-14, 64 KiB parça, tek kare yuvası).
- T4 ClockSync/FrameMetaRing/CSV, T5 ControlChannel (NTP ping, sınırlı giden kuyruk).
- T6 imleç (XFixes/XI2). **R2 kararı:** CURSOR_POS mantıksal çıkış pikseli (Android `cursor_rect` ile uyumlu).
- T7 bağlantı algılama/SessionFsm/IdrRetryGate/CLI, T8 FrameLoop döngüye çevrildi + RandrEventWorker.
- T9 StreamPipeline + R8 hata kancası, T10 Session + `maya-hostd`:
  - LoopDied → sınırlı yeniden kurma;
  - olaylar tek tek işlenir;
  - temiz kapanış: yoldaki kare ≤500 ms boşaltılır → BYE;
  - `health` satırı.
- T11 hw testleri yazıldı: 10 dk soak, backpressure, HwK14.

**Donanım koşusu (2026-12-13):**
- Geçenler: HwLoop, HwStream ×2 ve HwSession'ın 4 testi (en az bir koşuda); HwK14'ün 3 testi (run 2).
- Gerçek hata bulundu: oturum ilk IDR'den sonra durdu. Kayıp vblank olayı (`arms=1 vblanks=0`) ve kurtarma yolu yoktu → bekçi + settle (38cad2c, 3abbc17).
- **İlk uçtan uca yerel akış:** 532 kare / 9 s, seq_gaps 0, gecikme p50 3.4 / p99 4.6 ms.
- **Açık sorun:** DP-5 CRTC'si açıldıktan sonra vblank bazen 67 ms'de, bazen ~3.4 s'de geliyor, bazen 10 s'de hiç gelmiyor. Bağımsız `vbl_probe` ile ölçüldü. MIN_SCLK ve RandR yoklaması etken değil.
- **Olay (22:07):** Tekrarlı açma/kapamadan sonra GNOME Shell masaüstünü çizmeyi bıraktı (Mutter logical monitor assert'leri). Kullanıcı VT geçişiyle (Ctrl+Alt+F3 → F1) kurtardı. Veri kaybı yok.
- Ayrıntılar ve ham sayılar: [S08-hw-bulgular.md](../docs/olcumler/S08-hw-bulgular.md).

**Kalan işler:**
1. Enable/disable karakterizasyon spike'ı. Yalnızca kullanıcı onayıyla, art arda açılışlar arasında bekleme bırakılarak.
2. Çıkış yaşam döngüsü güvenliği: backoff, yeniden deneme sınırı, gerekirse mod yeniden uygulama. Mutter hızlı aç/kapa döngüsüne sokulmaz.
3. T11 hw koşusunun tamamı: HostdLocal10Min, Backpressure, HwCursor.
4. T12: tablet ile gerçek akış.
5. Son toplu inceleme ve küçük bulgu dalgası (defterde DEFERRED maddeleri).
6. ilerleme ve karar kapanışı.

**İlk gerçek tablet oturumu (2026-12-13, USB 2.0):** 3959 kare, `rejected=1`, yazma hatası 0. CSV örneklemi (ilk %5 atıldı, n=2792), yakalama → tablet swap:

| Aşama | p50 | p95 | p99 |
|---|---|---|---|
| Toplam | 21.0 ms | 36.1 ms | 52.8 ms |
| yakalama → tablet alımı (kodlama + USB) | 6.0 | 15.2 | 34.8 |
| alım → çözme (c2.mtk) | 11.0 | 15.8 | 20.6 |
| çözme → swap | 3.5 | 8.0 | 11.1 |

Ham veri: `docs/olcumler/ekler/s08/tablet/`.

**Kullanıcı geri bildirimi (ilk tablet görüntüsü):**
- Görüntü kalitesi çok iyi, gecikme kabul edilebilir. **İstek:** gecikme daha da iyileştirilsin → S10 (KPI-r1) ve S13. En büyük pay çözücüde; kuyruk (p95/p99) ise en çok yakalama → alım aşamasında.
- **Hata:** Super tuşuna basınca (GNOME genel görünümü) imleç tablette görünmüyor, işlevi sürüyor. S08 içinde düzeltiliyor.
- Ölçek hâlâ küçük: S12 kararı (%125–133) geçerli.

**Kural (kullanıcı geri bildirimi, 2026-12-13):** Ekranı etkileyen donanım testleri ve deneyler kullanıcıya önceden söylenip onay alınarak çalıştırılır. Bir sorun anında kullanıcıya söylemeden komut çalıştırılmaz.

### S07 — Host: renk + kodlama + hız kontrolü — 2026-12-03 — ✅
**Yapılanlar:**
- Plan: `docs/superpowers/plans/2026-11-26-s07-kodlama.md`. Subagent-driven (Sonnet uygulayıcı + inceleyici, görev başına), 10 görev + son inceleme.
- Kod (`host/src`, `maya_encode`): `VaContext/VaCaps`, bit yazıcı/okuyucu + EPB, HEVC VPS/SPS/PPS + slice header yazıcı ve ayrıştırıcı, `RateController` + `make_rc_config`, VPP RGB→NV12 dönüştürücü (dmabuf import), HEVC kodlayıcı (packed header), `ClockBoost` + `ClockBoostGovernor`, `EncodePipeline`. Araçlar: `encode_smoke`, `verify_stream.sh`, `gen_activity` seviyeleri, `dev-setcap` listesi.
- Testler: 217 birim (debug ve relwithdebinfo), hw: HwVa + 3 HwConvert (4/4), HwEncode 5/5, WhichPathWorks, encode_smoke SMOKE PASS.
- Ölçüm: `docs/olcumler/S07-encode-smoke.md`, `docs/olcumler/S07-pstate-olcum.md`. Ham loglar `docs/olcumler/ekler/s07/` ve `final/`.

**Kanıt (komut → sonuç):**
- encode_smoke (MIN_SCLK) → native p95 3.78 ms (≤ 8), 1472×920 1.34 ms (≤ 3), 2208×1380 2.61, 1960×1224 2.14; CPU %1.26 (< %5).
- verify_stream.sh → 5/5 PASS: B yok, SPS hedefleri doğru, en büyük Normal P 35/22/21/21/17 KB ≤ tavan, QP 19–26, Y 0–255.
- ffplay → renkler doğru, akıcı. Yazı "okunmuyor" yorumu ffplay küçültmesi + native %100 ölçeğinden. 1:1 kırpmalar keskin.
- Boost yok → native p95 9.26 ms (FAIL, referans). PEAK → 4.37 ms ama CPU %6.27 (FAIL).

**Kararlar (oturum içi, kod düzeyi):**
- R1: commit trailer `Co-Authored-By: Claude Opus 5.5`.
- R2: EPB H.265 §7.4.2'ye göre (sondaki `00 00` → `03` eklenir). Plan örneği kendi içinde çelişkiliydi.
- R3: **RC anti-windup:** `rate_adj_` en çok ±1 / 100 ms, −1 yalnızca hedefin %70'inin altında, >1 s boşlukta `rate_adj_` sıfırlanır ve `qp_init` tabanı kurulur. Tavan kuralı kare başı kalır. Neden: planın +1/kare kuralı 22↔42 QP limit döngüsü (~6 s) üretiyordu (simülasyon).
- R4: VPP girdi aralığı her zaman FULL (masaüstü RGB), yalnızca çıktı K-07'yi izler. Brief hatasıydı.
- R5: `stable_pstate` yolunda device+ctx açık tutulur, Aktif/Boşta'da seviye değiştirilir (ilk kare gecikmesi için).
- R6: levels segmenti kapıları n>0, idr>0, sıfır hata (durağan içerikte 30 Normal P şartı sağlanamaz). Zamanlama/CPU ölçümü relwithdebinfo'da.
- R7: **K-08 değişti: PEAK → MIN_SCLK** (yedek STANDARD). PEAK tüm GPU saatlerini sabitleyip APU güç bütçesini çalıyor (CPU ≈3.5× yavaş, 35–40 W). MIN_SCLK/STANDARD/MIN_MCLK kodlama hızı eşit (~6.2 ms boyunca paced), CPU cezası yok, ≈19 W. Toggle yardımcı iş parçacığında (latest-wins), boşta bırakma 2 s histerezis. Bedel: uzun boşluktan sonra ilk 1–2 kare yükselen saatte kodlanır.
- R8: hata hook'u → `FrameLoop::request_idr` bağlantısı **S08 şartı, yeniden deneme sınırıyla** (hook yalnızca başarılı kareden sonra veya son hatadan ≥100 ms sonra; FrameLoop ertelenmiş yakalamayı özyineleme değil döngüyle yapmalı).

**karar.md değişiklikleri:** K-08 (PEAK → MIN_SCLK, `f22c1ca`, 2026-12-03). §3.2 encode satırı S07 ölçümüyle güncellendi.

**Yapılamayanlar / nedenleri:** Yok. Hedefler tuttu. USB 3 ve gerçek içerikte (video/yazı) uzun koşu S10/S13.

**Sistemde bırakılan değişiklikler + geri alma:**
- hw ikililerine `setcap` (relwithdebinfo): `host/scripts/dev-setcap.sh` ile, her derlemede tekrar. Geri alma: `sudo setcap -r <dosya>` veya build dizinini silmek.
- `edid_firmware` reboot sonrası yeniden yazıldı (çalışma zamanı, reboot'ta sıfırlanır).
- **udev değişikliği yok** (render node `stable_pstate` yetkisiz çalışıyor, sysfs yolu kurulmadı). DPM koşu sonunda `auto`, sanal çıkış kapalı.

**Açık sorunlar / aktarılanlar (ledger TRIAGE):**
- **S08 sözleşmesi:**
  - `on_encoded` yakalama iş parçacığında, `on_frame` içinde çalışır. `EncodedFrame` span'ı yalnızca callback süresince geçerli: `try_submit` içinde memcpy, **boyutu 2 MB gönderici tamponuna karşı kontrol et**, hata say, asla kesme (native coded_size tavanı 2.7 MB).
  - IDR istekleri kontrol iş parçacığından yalnızca `FrameLoop::request_idr()` ile.
  - Pipeline `on_error` hook'u → `FrameLoop::request_idr()` (R8, yeniden deneme sınırlı).
  - Callback içinde `last_record()` import/vpp/encode/total/bytes verir. `seq` yok, S08 verir.
  - `PipelineStats` tek iş parçacıklı (S10 anlık görüntü alacak).
  - **Kapatma sırası:** `FbCache.set_on_evict({})` → pipeline → converter → encoder → VaContext.
  - **Mod değişimi:** converter + pipeline yeniden kurulur, `encoder.configure` yeniden kullanılabilir.
  - `ClockBoostGovernor` için eager acquire seçeneği var.
- **S10/S12:** ölçekli modlarda NV12 padding şeridi başlatılmamış (conformance window dışı, görsel kontrol). Okunabilirlik: native %100'de yazı küçük (ffplay küçültmesi dahil), varsayılan mod/ölçek S12 A/B ölçümüyle.
- **S13 (ertelenen triage):** bitio/EPB sınır vektörleri, SPS/PPS golden testi, ayrıştırıcı doğrulaması (`temporal_id_plus1`), eksik seq-header testi, RC ölü bant ayarı (%70–100 ölü bant bazı sabit durumlarda ~2 QP kalite bırakıyor, hedefin %76'sında oturuyor; talep adımı sonrası ~1 s'de 1.85× aşım, USB 2'de güvenli), `prev_adjust_bps_` boşlukta sıfırlanmıyor.
- Düşürüldü: MaxFrameSize yorumu, poc_lsb sabiti, LRU ölü yol, QpControlsSize, T7 eskimiş maddeleri.

**Bir sonraki oturuma notlar:**
- Sıradaki: S08 (`sessions/S08-host-tasima-kontrol-imlec.txt`), sonra S10.
- Reboot sonrası hw testlerinden önce: `echo 'DP-5:edid/maya-ideatabpro.bin' | sudo tee /sys/module/drm/parameters/edid_firmware` (kullanıcı onayıyla).
- Her derlemeden sonra `host/scripts/dev-setcap.sh` (relwithdebinfo hw ikilileri dahil). Zamanlama ölçümü durağan masaüstünde ve relwithdebinfo'da.
- AMD render node'u sabit yazma (renderD129 şu an).

### S09 — Android istemci çekirdeği — 2026-11-26 — ✅
**Yapılanlar:**
- Plan: `docs/superpowers/plans/2026-11-25-s09-android-cekirdek.md`. Worktree `../maya_mirror-s09` (dal `s09-android`), S06 ile paralel. Subagent-driven (Sonnet uygulayıcı + inceleyici, görev başına). `b57da03` ile main'e birleşti.
- Bileşenler (`android/`): C++ NDK çekirdek (AuPool/AuQueue, NetReader, Session, Decoder + RecoveryPolicy, Renderer GLES, Stats/trace, HELLO/CONFIG, imleç), Kotlin kabuk (Display.Mode, 120 Hz `preferredDisplayModeId`, self-test köprüsü). Host araç tarafı: `testsend` bozma/kesme modları.
- Testler: native ctest 72/72, host ctest 72/72, `testDebugUnitTest`, `connectedDebugAndroidTest` 4/4.
- Ölçüm: `docs/olcumler/S09-android-istemci.md`, G8 eki. Ham loglar `docs/olcumler/ekler/s09/`.

**Kararlar (oturum içi, kod düzeyi):**
- R1: "decode→swap p95 ≤ 10 ms" = `render_us` p95 (t_swap − t_decoded). Kullanıcı onayı 2026-11-25.
- R3: `hello_caps_golden.json` 3 codec listeler (hvc1, av01, avc1; G6 verisi). Ayrıştırıcı biçimli JSON kabul eder.
- R4: iz slotları seq etiketli. Nearest 1:1'e katlanınca inset yok.
- `t_decoded` = çıkış callback zamanı. İşçiye atlama `render_us` içinde sayılır.
- Başlangıçta tek IDR isteği, nedeni başlangıç sebebiyle (`Decoder::start(..., initial_idr_reason)`).
- Hata enjeksiyonu self-testi (`selfTestInjectError`): flush ve recreate kurtarması cihazda doğrulandı.

**Kanıt (komut → sonuç):**
- `connectedDebugAndroidTest` → 4/4. `SELFTEST inject kind=flush|recreate recoveries=1 decoded_after=165`.
- 60 s akış → 60.5 fps, drop 0, render_us p95 ≤7.7 ms. 10 s düzeltme sonrası `recv=600 dec=599 idr_requests=1`.
- G8 GLES 4 koşu ✅ (K-07 full doğrulandı). G10 GLES ✅.

**karar.md değişiklikleri:** K-07'ye "[DOĞRULANDI, GLES yolu, S09]", §13'e 2026-11-26 satırı. Karar değişmedi.

**Yapılamayanlar / nedenleri:** Gerçek host yok (S07/S08), testsend ile ölçüldü. Gerçek bozuk akışta kurtarma tetiklenmedi (c2.mtk gizliyor), enjeksiyonla doğrulandı.

**Açık sorunlar / aktarılanlar (ledger TRIAGE):**
- S10: HELLO düşmanca girdi (JSON sayı taşması, tekrar anahtar, sondaki çöp, BYE kısa payload). Arka plan→ön plan kesin dönüş süresi (şimdi ≈3 s üst sınır). STATS kümülatif anlamı `PROTOCOL.md`'ye yazılmalı. Overlay bağlantısı.
- S12: imleç `shape_id` önbelleği. Sistem çubukları `onWindowFocusChanged`'da yeniden gizlenmeli (şimdi yalnız `onCreate`). Geçersiz Surface → null = yok edildi sayılıyor. En-boy farkı <%0.5 ise 1 px letterbox doldurulmalı (1960×1224).
- S13: DVFS/ısı (kısa koşu hızlı), APerformanceHint + `vendor.mtk.vdec.cpu.boost` değerlendirmesi, decoder yeniden kurma retry, ölü bağlantıda `acquire_wait`, kesilebilir connect, `record_stats` seqlock, `held_au_` boşaltma, testsend kesme uç durumu (kısa ilk VCL NAL), perf-hint render süresi swap içeriyor.
- S14: `cppFlags` C++20/-O2 tekrarı, `cmake_minimum_required` 3.22.

**Sistemde bırakılan değişiklikler + geri alma:** Tablette `dev.mayamirror.client` (debug) kurulu: `adb uninstall dev.mayamirror.client`. Sistem ayarına dokunulmadı. Instrumented koşu debug APK'yi kaldırır, `./gradlew installDebug` ile yeniden kurulur.

**Bir sonraki oturuma notlar:**
- Sıradaki: S07, sonra S08, sonra S10 (S10, S08'e bağlı).
- Tablet uygulaması kurulumu: `cd android && ./gradlew installDebug`. Akıştan önce `adb reverse tcp:27183 tcp:27183; adb reverse tcp:27184 tcp:27184`. Tablet ekranı açık ve kilitsiz olmalı.
- Çözücü işlevlerinde `releaseOutputBuffer`'ı asla `onOutput` içinde çağırma.

### S06 — Host: sanal çıkış + KMS plane yakalama + kare saati — 2026-11-26 — ✅
**Yapılanlar:**
- Plan: `docs/superpowers/plans/2026-11-25-s06-cikis-yakalama-saat.md`. Uygulama subagent-driven (Sonnet uygulayıcı + Sonnet inceleyici, görev başına), S09 ile paralel.
- Kod (`host/src`): `common/drm_device` (AMD kartı vendor 0x1002 ile dinamik, UNIVERSAL_PLANES+ATOMIC), `capture/{fb_cache,kms_plane_capture}` (kopyasız dmabuf, GEM handle hemen kapanır, çok düzlemli FB → ENOTSUP, SRC_* prop id'leri bir kez çözülür), `output/{randr,randr_xcb,virtual_output}` (aç: sysfs `on`; kapat: RandR off → sysfs `off`), `clock/{frame_pacer,vblank_util,log_throttle,frame_loop}`.
- Testler: 138 birim (debug ASan/UBSan + release), 7 hw (`ctest --preset debug-hw`). Betikler: `host/scripts/{dev-setcap.sh,gen_activity.sh}`, `host/packaging/udev/70-maya-mirror.rules` (taslak).
- Ölçüm: `docs/olcumler/S06-capture-smoke.md` (hw 7/7; boşta 0 uyanış; kaydırma 59.91 FB/s; fb_unique 2; fd 9→9, GEM max 1).

**Kararlar (oturum içi, kod düzeyi):**
- R1: XDamage her olayda hemen `subtract`; Aktifken hasar iyileştirme zamanlayıcısını sıfırlar (son güncellemenin kaybolmaması için).
- R4: `FramePacer::on_capture_failed` — başarısız yakalamada IDR/iyileştirme kaybolmaz. DRM fd `O_NONBLOCK`; 8 boş uyanış → ENODEV.
- `wakeups_idle` = Idle'da uyanıp Idle kalan uyanışlar. `set_sender_busy`/`request_idr` döngü iş parçacığından çağrılırsa senkron uygulanır.
- İki xcb bağlantısı: VirtualOutput istek/cevap, FrameLoop olaylar.

**Sistem değişiklikleri (onaylı, geri alma yazılı):** `video` grubu, udev taslak kuralı, `shellcheck` (apt), `edid_firmware` çalışma zamanında yeniden yazıldı (reboot sonrası boş geliyordu), hw ikililerine setcap.

**Açık sorunlar / sonraki oturumlara aktarılanlar:**
- S07: VPP, dmabuf'tan `on_frame` içinde gönderilmeli (veya fd `dup`). `apply_sync` hata dönüşleri yutuluyor (küçük).
- S08: `on_randr_event` yakalama iş parçacığında bloklayan X sorgusu yapıyor → işçi iş parçacığına taşı (`GetScreenResourcesCurrent`). Her `enable()` sonrası KMS yolu yeniden çözülüp capture/loop yeniden kurulmalı; `disable()` öncesi döngü durdurulmalı. `enable()` TearFree açmıyor (S08 açmalı). K-14 yolu (busy, catch-up, IDR, Refinement) için hw testi eklenmeli. XFixes imleci premultiplied → protokol premultiplied değil, host dönüştürmeli.
- S11: `edid_firmware` kalıcılığı (reboot'ta boş). udev kuralı kesinleşecek. Küçük temizlikler (çift GetResources, xcb hata olaylarının loglanması, smoke sinyal sonrası kaydırma bloğu).
- S12 (kullanıcı geri bildirimi 2026-11-26): native %100'de yazı küçük, %200 büyük; kullanıcı hedefi **%125–133** (%150 fazla). Varsayılan mod (native / 2208×1380 / yeni 2352×1472) S12'de A/B okunabilirlik + gecikme/bant ölçümüyle seçilecek. S11 EDID tercih edilen modu ve S13 KPI-r2 bunu izler. Bkz. karar.md K-02/K-03, §13.
- S05 `roundtrip` testi ağır paralel derleme altında iki kez zaman aşımına düştü; tek başına geçiyor. S06 ile ilgisiz.

**Bir sonraki oturuma notlar:**
- Reboot sonrası hw testlerinden önce: `echo 'DP-5:edid/maya-ideatabpro.bin' | sudo tee /sys/module/drm/parameters/edid_firmware` (kullanıcı onayıyla).
- Sıradaki: `sessions/S07-host-renk-kodlama-hiz-kontrolu.txt`. (S09 cihaz adımları 2026-11-26'da tamamlandı, S09 kaydına bakın.)

### S05 — Protokol + host iskeleti + test araçları — 2026-11-20 — ✅
**Yapılanlar:**
- Plan: `docs/superpowers/plans/2026-11-20-s05-protokol-iskelet.md` (kontrat).
- Uygulama: 4 Sonnet uygulayıcı + 1 Sonnet gözden geçirici.
- `protocol/` (`021c3c5`):
  - `maya_proto.h` (C11, sizeof'lar static_assert'li)
  - `maya_proto_codec.hpp` (header-only, istisnasız, tahsissiz, `StreamReassembler`)
  - `PROTOCOL.md`
  - testler (alloc sayacı dahil)
- `host/` iskeleti (`1c5e43c`):
  - CMake + presetler (debug ASan/UBSan, release, relwithdebinfo), `maya_warnings`
  - pkg-config ile 9 bağımlılık bulunuyor (henüz bağlanmıyor)
  - `src/common`: log, clock, unique_fd, Result, config
  - `maya-hostd --version`
  - README "Host derleme" bölümü
- Test verisi `host/tests/data/short_1472x920.hevc` (180 AU, 773 KB; `.gitignore` istisnası) (`cb13829`).
- Araçlar (`6c09775`):
  - `tools/common/{annexb,sock}`
  - `maya-testsend`, `maya-testrecv`
  - `tests/integration/roundtrip.sh`: tam tur `cmp`, throttle'lı tur, gönderici öldürme turu
- Gözden geçirme düzeltmeleri (`130f210`):
  - reassembler: hata sonrası commit no-op, scratch'ten büyük bilinmeyen tip atlama, güçlendirilmiş tahsis testi
  - `Result` istisnasız (abort)
  - socket: `SO_SNDTIMEO` + stop bayrağı, connect timeout mesajı
  - BYE makroları, kısa HELLO/CONFIG hatası, `RESOURCE_LOCK`

**Kanıt (komut → sonuç; orkestra şefi bağımsız doğruladı):**
- `cmake --build --preset debug|release` → 0 uyarı
- `ctest --preset debug` → 68/68 (ASan/UBSan). `ctest --preset release` → 68/68
- `maya_tests --gtest_filter='Reassembler.*'` → 12/12, 8 ms (sonsuz döngü yok)
- `clang-format --dry-run --Werror` temiz. `gcc -std=c11 -fsyntax-only maya_proto.h` temiz. clang++ ile codec sözdizimi temiz (NDK benzetimi).
- roundtrip: 180/180 kare, `cmp` aynı. Localhost gecikme p50 0.13 ms / p99 0.28 ms, RTT ≈0.26 ms.

**Olay:** Güçlendirilmiş `NoAllocationsOnHotPath` testi geliştirme sırasında sonsuz döngüye girdi. Kullanıcı htop'ta fark etti, süreç sonlandırıldı. Kök neden testin kendisiydi (256 B scratch'e 500 B besleme → kalıcı ScratchTooSmall → boş `write_area` → n=0 döngüsü). Test düzeltildi, `ASSERT_FALSE(area.empty())` korumaları eklendi. Kural: testler daima `timeout` ile çalıştırılır.

**S06/S08/S09 için notlar:**
- Protokol tek doğru kaynağı: `protocol/maya_proto.h` + `PROTOCOL.md` (planlama.md §3.3 güncellendi).
- `StreamReassembler` sözleşmesi: beslemeler arasında `next()` false dönene kadar boşaltılmalı. Ürün okuması `write_area()/commit()` ile sıfır kopya yapılır.
- testsend kapanış sırası: önce video `shutdown(SHUT_WR)`, sonra kontrol kanalından BYE. hostd (S08) aynı sırayı izlemeli, yoksa uçuştaki video kaybolur.
- `Result`: `Err(code,msg)` her `Result<T>`'ye örtük dönüşür. Hatalı `value()` abort eder.
- `sock.hpp` yalnızca araçlar içindir. S08'in `transport/stream_server` ürün kodu bunu örnek alır, ama kopyalamak yerine kendi epoll tabanlı hâlini yazar.
- İmleç pikselleri BGRA bellek düzeninde. S09 GLES yüklemesinde `GL_BGRA_EXT` veya swizzle kullanılmalı.

**Sistemde bırakılan değişiklikler:** apt: 4 adet xcb `-dev` paketi.

**Bir sonraki oturuma notlar:** Sıradaki: `sessions/S06-host-sanal-cikis-yakalama-kare-saati.txt`. S09, S05'ten sonra paralel başlayabilir.

### Ara karar — USB 2.0 referans bağlantı — 2026-11-20
- **Kullanıcı kararı:** Proje USB 3 olmadan, USB 2.0'a göre final hale getirilecek. Gerekçe: kullanıcıda USB 3 kablo yok, GitHub'da paylaşılacak ve topluluğun çoğunda da yok.
- **Uygulanan belge değişiklikleri:**
  - karar.md K-10, K-12, §3 diyagramı, §5 kabul ölçütü, §8, §9, §13
  - planlama.md §3.4 ve §6
  - CLAUDE.md mimari özeti
  - S10, S11, S13, S14 prompt'ları
- **Özü:**
  - USB 2 RC profili varsayılan ve KPI'lar USB 2'de ölçülür
  - USB 3 otomatik algılanan, doğrulanmamış bonus
  - USB 2'de uyarı yerine bilgi notu
  - S13'teki USB 3 tekrarı opsiyonel
  - Kurulum belgesinde "herhangi bir kablo yeterli" yazacak
- **Kayıtlı not:** GitHub kitlesi için çoklu donanım desteği (Intel/NVIDIA host, Wayland, başka tabletler) v1.0 sonrası ayrı bir karar konusu. Şimdiki kapsamda değil.

### S04 — Taşıma fizibilitesi + FAZ 0 KAPANIŞI — 2026-11-19 — ✅ (M0 ✅)
**Yapılanlar:**
- USB bağlantısı kontrol edildi: C-C ve A-C kablolar USB 2.0 (480 Mbps). MTP denemesi değiştirmedi. Kullanıcı kararı: USB 2.0 ile ölç ve tasarla, USB 3 kablo sonra alınacak.
- Spike'lar (Sonnet alt ajanlar):
  - `spikes/S04-transport/host/tbench` (C++20; adb + AOA libusb; selftest)
  - `spikes/S04-transport/android` (`dev.mayamirror.bench`; adb + AOA)
- AOA'da üç hata kök nedeniyle çözüldü:
  1. her ikinci mesaj kaybı (`f_accessory` mesaj semantiği)
  2. büyük okuma / `available()` → EINVAL
  3. yarım oturumdan kalan veri → USB reset
- adb ve AOA'nın tam ölçüm setleri (64 KB, tek yazma, 32/128 KB imleç) → `docs/olcumler/G7-tasima.md`
- **Faz 0 kapanışı:**
  - karar.md §6'ya "Sonuç" sütunu eklendi (G1–G13)
  - `FAZ-0 TESTİ` etiketi 0, lejant `[ÖLÇÜLECEK: SNN]` oldu
  - §3.2 bütçesi ölçülen aşamalarla güncellendi
  - K-12 kesinleşti, K-10'a bağlantı profili eklendi, M6 güncellendi, §13'e 2 kayıt
- planlama.md §3.4 ve §4 S15 güncellendi. S07, S08, S13 ve S15 prompt'ları güncellendi. Tutarlılık denetimi (Sonnet) yapıldı.

**Kanıt (komut → sonuç):**
- `tbench --mode adb --test all --chunk 65536` → 24.7 MB/s, 256 KB p50/p99 11.6/18.7 ms, 2 MB 94/105 ms, imleç (IDR sırasında) 41/85 ms.
- `tbench --mode aoa --test all --chunk 65536` → 9.6 MB/s, 256 KB 19.3/98.2 ms, 2 MB 207/492 ms, imleç 6/88 ms. Tablet logu 19 235 mesaj, 0 hata.
- `grep -c 'FAZ-0 TESTİ' karar.md` → 0.

**Ölçüm özetleri:** `docs/olcumler/G7-tasima.md`

**Faz 0 özeti (G1–G13):** karar.md §6 Sonuç sütunu.

**Yapılamayanlar / nedenleri:**
- USB 3 ölçümü yapılamadı (kablo yok). S13'e görev olarak eklendi.

**Açık sorunlar / riskler:**
1. USB 2'de büyük kareler imleci bekletiyor (adb FIFO). USB 2 RC profili bunu ≤ 4 ms'e sınırlıyor, ama video içeriğinde kalite düşecek.
2. adb RTT p99 6–8 ms (USB 2). KPI p99 bütçesinde göz önünde bulundurulmalı (S10).

**Sistemde bırakılan değişiklikler + geri alma:**
- Tablette `dev.mayamirror.bench` kurulu. Kaldırmak için `adb uninstall dev.mayamirror.bench`. Tablet normal moda döndü (USB reset ile; `17ef:201c`, adb çalışıyor).
- Tabletin USB işlevi denemeden sonra `adb`'ye geri alındı (`svc usb setFunctions`).
- Host: yeni udev kuralı veya apt paketi yok (`libusb-1.0-0-dev` zaten kuruluydu, `51-android.rules` izinleri yeterli).

**Bir sonraki oturuma notlar:**
- Faz 0 bitti, ürün kodu S05'te başlıyor. planlama.md §3 sözleşmesi Faz 0 sonuçlarıyla güncel.
- AOA bir gün yeniden ele alınırsa `f_accessory` kurallarını oku (G7 belgesi, "AOA ile ilgili bulgular").
- Sıradaki: `sessions/S05-protokol-ve-host-iskeleti.txt`.

### S03 — Tablet fizibilitesi — 2026-11-19 — ✅
**Yapılanlar:**
- Android SDK kuruldu: Google repo index → cmdline-tools (SHA1 doğrulandı) → sdkmanager paketleri. Lisanslar S03 talimatıyla kabul edildi.
- adb sunucusu SDK 37.0.1 sürümüyle yeniden başlatıldı. Sistemdeki `/usr/bin/adb` (34.0.4) kullanılmıyor.
- `spikes/S03-probe-app` (AGP 9.5.0, Gradle 9.6.0, Sonnet alt ajan):
  - komutlar: caps / decode / show / modes
  - `run_probe.sh`
  - `analyze_png.py` (orkestra şefi)
  - cfg 3 ve 4 eklendi (cpu boost ve yalnız operating-rate)
- Ölçümler:
  - G6 matrisi (4 mod × 3 codec × 5 yapılandırma = 60 koşu) + odaklı tekrar (27 koşu)
  - VCN4 HEVC/H.264 SSIM-bit karşılaştırması
  - G8 renk, G10 kırpma (screencap), G9 panel modu (+ SurfaceFlinger)
- Tablet `media_codecs_c2.xml` ve `media_codecs_performance.xml` → `docs/olcumler/ekler/`
- karar.md: §2, §3.2, K-07, K-09, K-16, K-18, §6, §13. planlama.md §3.4 ve S07, S09 prompt'ları güncellendi.

**Kanıt (komut → sonuç):**
- `run_probe.sh decode-matrix` → 60/60 koşu 600/600 kare, ≈60.1 fps, 0 hata. Native HEVC cfg2 p50 9.95 / p95 13.87 ms.
- Odaklı (3 koşu ort., native cfg2): H.264 8.54/11.43, HEVC 10.11/13.30, AV1 9.88/13.31 ms.
- SSIM ≈0.9955: HEVC 4.9 Mbps, H.264 11.6 Mbps.
- G8: limited → (0, 255, 0, 255), full → (20, 235, 0, 255).
- G10: native `RRGGKK` 4 kenar; ölçekli modlarda simetrik ve ölçekle orantılı.
- G9: `preferredDisplayModeId` → SF 120 Hz; yalnız `setFrameRate(60)` → SF 60 Hz.

**Ölçüm özetleri:** `docs/olcumler/G6-tablet-cozucu.md`, `G8-renk-araligi.md`, `G9-panel-modu.md`, `G10-kirpma.md`, `ekler/tablet-caps.json`, `ekler/tablet-modes.json`

**Önemli bulgular:**
1. Ayrı `c2.mtk.*.decoder.lowlatency` bileşenleri var. Gecikmeyi asıl düşüren operating-rate (yokken ≈16–19 ms). `low-latency` tek başına etkisiz.
2. Native çözme ≈10/13 ms, hedef 8 ms aşıldı. Düşük modlar belirgin hızlı değil, yani mod düşürme gecikme yedeği değil. KPI bütçesi yine tutuyor (S10'da ölçülecek).
3. Çözücü 87 koşuda bir kez CodecException ile düştü. Kurtarma yolu zorunlu (K-14/K-16).
4. **USB bağlantısı 480 Mbps (USB 2.0):** mevcut C-C kablo büyük olasılıkla USB 2.0. S04 öncesi USB 3 kablo veya A-C kablo ile USB-A 3.x portu denenmeli.

**Yapılamayanlar / nedenleri:**
- GLES (AImageReader) yolunda renk aralığı doğrulaması: ürün renderer'ı S09'da. Orada zorunlu görev olarak eklendi.

**Açık sorunlar / riskler:**
1. USB 2.0 kablo, S04 taşıma ölçümlerini geçersiz kılar. Kullanıcıdan USB 3 bağlantı istenecek.
2. Decode p95 ≈13 ms. S13'te cpu boost ve ADPF ile iyileştirme denenecek.

**Sistemde bırakılan değişiklikler + geri alma:**
- `~/Android/Sdk` (≈ birkaç GB). Silmek için `rm -rf ~/Android/Sdk`.
- Tablette `dev.mayamirror.probe` kurulu. Kaldırmak için `adb uninstall dev.mayamirror.probe`. Test akışları `/sdcard/Android/data/dev.mayamirror.probe/files/` altında, uygulamayla birlikte silinir.
- Tabletin sistem ayarlarına dokunulmadı. Yalnızca kullanıcı USB hata ayıklamayı açtı.
- `.bashrc` değişmedi.

**Bir sonraki oturuma notlar:**
- adb: `~/Android/Sdk/platform-tools/adb` (tam yol). `export ANDROID_HOME=$HOME/Android/Sdk`.
- Tablet ekranı kilitliyken yüzey oluşmuyor. Probe `KEYCODE_WAKEUP` gönderiyor, kullanıcı kilidi açık tutmalı.
- Sıradaki: `sessions/S04-tasima-fizibilitesi-ve-faz0-kapanisi.txt`. **Önce USB 3 bağlantı** (speed=5000) sağlanmalı.

### S02 — Yakalama ve kodlama fizibilitesi — 2026-11-19 — ✅
**Yapılanlar:**
- Spike'lar:
  - `spikes/S02-common/` (`kms_util.h`, `activity.sh`, `vout.sh`)
  - `S02-fbprobe` (fbprobe + `run_g3.sh`, `run_g13.sh`)
  - `S02-vaenc` (libva HEVC probe + `run_g5_modes.sh`)
  - `S02-xdamage`
  - `S02-setup` (ayrıcalık kurulumu, `recap.sh`, `dpm_high_test.sh`)
  - `S02-streams` (test akışı üretici)
- vaenc'teki iki hata düzeltildi: VA fourcc (BGRX), packed header sırası. Asıl kök neden Mesa'nın slice header şartı.
- Mesa 25.2.8 kaynağı incelendi: `radeon_vcn_enc.c`, `picture_hevc_enc.c`, `radeon_vcn_enc_1_2.c`.
- 6 ölçüm belgesi (G3, G4, G5, G11, G12, G13) ve 18 test akışı (`docs/olcumler/test-akislari/`, README commit'li) üretildi.
- karar.md: K-04, K-05, K-08, K-09, K-10, K-23, §3.2, §6, §13. planlama.md §3.4 ve §4 S07 güncellendi. S06, S07 ve S13 prompt'ları güncellendi.

**Kanıt (komut → sonuç):**
- G4: kmsgrab → hevc_vaapi, 1199 kare/20 s, CPU %4.6. Kare PNG'si görsel olarak doğru.
- G5: `run_g5_modes.sh` → native p50 9.09 ms (auto), `dpm_high_test.sh` → 3.81 ms. 1472×920: 2.76 / 1.32 ms.
- G11: FFmpeg çıktısının trace_headers'ında `sps_max_dec_pic_buffering_minus1=1`, `reorder=0`, `latency=0`, BT.709 limited.
- G12: QP 22/30/40 → 82/34/7 KB.
- G13: tekrar %0.67 (eDP 144) / %0.44 (eDP 60).
- Durağan masaüstü: 25 s'de 56 flip (%3.7, kısa patlamalar).

**Ölçüm özetleri:** `docs/olcumler/G3-scanout-fb.md`, `G4-va-import.md`, `G5-encode-suresi.md`, `G11-sps-vui.md`, `G12-kare-basi-qp.md`, `G13-karisik-kadans.md`, `test-akislari/README.md`, `ekler/vainfo-amd.txt`

**Önemli bulgular (mimariyi etkiledi):**
1. **Mutter X11 tam ekran hasarı:** eDP'deki her hareket DP-5 flip'i üretiyor, XDamage de ayırt etmiyor. Aynı içerikli kare 117 B. K-05 güncellendi. GPU karo-farkı S13'te opsiyonel.
2. **VCN saati darboğaz:** DPM auto'da vclk 800 MHz'te kalıyor (native 9.1 ms). Yüksek saatte 3.8 ms. S07'de `ClockBoost` mekanizması.
3. **Mesa VCN parametre setlerini kendisi yazmıyor:** packed VPS/SPS/PPS + **packed slice header** şart. Mesa SPS alanlarını ayrıştırıp yeniden yazıyor, DPB ve VUI kontrolü bizde.
4. **Hizalama 64×16.** FFmpeg 6.1 hevc_vaapi 2208×1380'de kırpmayı yanlış yazıyor (2240×1388). Kendi header yazıcımız doğru yazmalı (S07 doğrulaması).
5. **AV1 kodlaması HEVC'den ≈%10 hızlı** (kaba). Codec kararı S03'te G6 ile.
6. vblank `EBUSY` çıkış açıldıktan sonra geçici, yeniden deneme gerekir. S01'deki "sudo gerekli" yorumu düzeltildi.

**Yapılamayanlar / nedenleri:**
- Doğrudan libva AV1 spike'ı yazılmadı. FFmpeg ile kaba karşılaştırma yapıldı, belgelendi.
- vaenc packed slice header göndermiyor, bu yüzden çıktısı çözülemiyor. G11 kanıtı FFmpeg çıktısı ve Mesa kaynağından geldi. Tam header yazıcısı S07'de.
- VBR yedeği ince ayarlanmadı (birincil CQP).

**Açık sorunlar / riskler:**
1. VCN saat yükseltme mekanizması belirsiz (stable-pstate ioctl yetkisi / sysfs manual). S07'de denenir.
2. Kendi conformance window yazımımızın Mesa tarafından doğru uygulanması S07'de doğrulanmalı.
3. Laptop aktifken VCN'nin sürekli çalışmasının güç maliyeti S13'te ölçülecek.

**Sistemde bırakılan değişiklikler + geri alma:**
- `spikes/S02-fbprobe/build/fbprobe`, `spikes/S02-vaenc/build/vaenc`, `spikes/S02-setup/build/ffmpeg-kms` üzerinde `cap_sys_admin=ep`. Reboot'ta KALIR (dosya yeteneği). Geri alma: `sudo setcap -r <dosya>` ya da build dizinlerini silmek.
- `card2-DP-5/status` sahibi `vertex` (reboot'ta root'a döner).
- `edid_firmware` parametresi set (reboot'ta sıfırlanır). Sanal çıkış KAPALI (`status=off`). eDP 144 Hz. DPM `auto`.
- apt: `libva-dev`, `vainfo`, `xdotool`.

**Bir sonraki oturuma notlar:**
- S03 için test akışları hazır: `docs/olcumler/test-akislari/` (yerel, 54 MB). Reboot sonrası da duruyor. Gerekirse `spikes/S02-streams/gen_test_streams.sh` ile yeniden üretilir. Ön koşul: S02 setup betiği yeniden çalıştırılmalı, çünkü chown reboot'ta gider.
- Sudo adımları betiklenip kullanıcının terminalinde çalıştırılıyor. Dosya yetenekleri yeniden derlemede kaybolur (`recap.sh`).
- Sıradaki: `sessions/S03-tablet-fizibilitesi.txt`. Tablet USB 3 kabloyla takılı ve USB hata ayıklama açık olmalı.

### S01 — Altyapı + sanal ekran fizibilitesi — 2026-11-19 — ✅
**Yapılanlar:**
- git deposu (`main`): ilk commit, `.gitignore`, README.
- EDID üretici `host/tools/edid/gen_edid.py` (TDD, 12 test). `maya-ideatabpro.bin` `edid-decode --check` sonucu PASS.
- vblank ölçüm aracı `spikes/S01-vblank/vblank_probe.c`.
- G1 test betikleri `spikes/S01-g1/g1_runtime_test.sh` ve `g1_cycle_test.sh`.
- G2 ve G1 belgeleri yazıldı. karar.md K-01, K-02, K-20, §6 ve §13 güncellendi. planlama.md §3.2'ye konnektör yazıldı. S06 prompt'u `status=off` olarak düzeltildi.

**Kanıt (komut → sonuç):**
- `python3 -m pytest host/tools/edid -q` → 12 passed
- `edid-decode --check host/tools/edid/maya-ideatabpro.bin` → EDID conformity: PASS, uyarı yok
- `status=on` → `connected`, 4 DTD + 640×480. `xrandr`: DisplayPort-4 connected. GNOME Ekranlar: "MMR 13"" ikinci ekran (kullanıcı teyidi + ekran görüntüsü).
- `vblank_probe DP-5 600` (2944×1840) → mean 16.7122 ms, std 0.0029 ms, missed 0
- 5/5 döngü: on → connected, off → disconnected, Monitors: 1

**Ölçüm özetleri:** `docs/olcumler/G1-sanal-ekran.md`, `docs/olcumler/G2-konnektor-eslemesi.md`

**karar.md değişiklikleri:**
- K-01 mekanizma kesinleşti (DP-5, Yol A, `status=off`).
- K-02 EDID uyumluluk eklemeleri, üretici MMR.
- K-20 kapatma yöntemi. §6 G1/G2 sonuçları. §13'e iki satır.

**Yapılamayanlar / nedenleri:**
- G2'de USB-C ↔ DP-N eşlemesi fiziksel olarak kesinleştirilemedi (harici monitör yok). Risk düşük ve belgelendi.

**Açık sorunlar / riskler (sonraki oturumlar için):**
1. `drmWaitVBlank`, CRTC index 1'de yetkisiz kullanıcıda `EBUSY` veriyor (eDP/index 0'da sorun yok). S06'da `CAP_SYS_ADMIN` ile ve `drmCrtcQueueSequence` alternatifiyle test edilmeli.
2. Sanal pixel-clock −%0.19 sistematik sapma (≈59.84 fps). S10'da 120 Hz panelde görsel etki gözlenecek.
3. `edid_firmware` reboot'ta sıfırlanıyor. S11'de kalıcı yol seçilecek.
4. sysfs `status` dosyası root'a ait ve kullanıcı `video` grubunda değil. S06'da geliştirme udev kuralı gerekecek.

**Sistemde bırakılan değişiklikler + geri alma:**
- `/lib/firmware/edid/maya-ideatabpro.bin` (kalıcı) → `sudo rm /lib/firmware/edid/maya-ideatabpro.bin`
- `edid_firmware = DP-5:edid/maya-ideatabpro.bin` (reboot'a kadar) → `echo '' | sudo tee /sys/module/drm/parameters/edid_firmware`
- `card2-DP-5/status = off` (reboot'a kadar). Sanal çıkış KAPALI, Monitors: 1.
- GRUB, initramfs, udev ve systemd değişikliği yok.

**Bir sonraki oturuma notlar:**
- Sanal çıkışı açmak için G1 belgesindeki "Yol A" komutları. Reboot sonrası önce firmware zaten yerinde; yalnızca `edid_firmware` yazılır, ardından `status=on`.
- sudo bir TTY gerektiriyor. `!` önekiyle çalışmıyor. Sudo adımları betik haline getirilip kullanıcının kendi terminalinde çalıştırılıyor, loglar `spikes/SNN-*/logs/` altında.
- Sıradaki: `sessions/S02-yakalama-kodlama-fizibilitesi.txt` (S03 ile sıra değişebilir).

### Faz 1 — Mimari kararlar ve plan — 2026-11-19 — ✅
**Yapılanlar:**
- Laptop donanım keşfi yapıldı. Araştırma ve doğrulama ajanları çalıştırıldı.
- karar.md (K-01…K-23, G1–G13) yazıldı. Uygulayıcı kontrolü ve çelişki denetimi yapıldı, düzeltmeler §13'te.
- CLAUDE.md yazıldı.
- sessions/planlama.md, ilerleme.md, S01–S15 oturum dosyaları yazıldı.

**Sistemde bırakılan değişiklikler:** Yok. Yalnızca okuma komutları çalıştırıldı.

**Bir sonraki oturuma notlar:**
- Proje henüz git deposu değil (S01'de `git init`).
- Eksik araçlar: `edid-decode`, `drm_info`/`modetest`, Android SDK/NDK, `libva-dev`, xcb `-dev` paketleri.
- Secure Boot açık, lockdown=integrity. debugfs'e yazılamaz.
