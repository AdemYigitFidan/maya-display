# S09 — Android istemci çekirdeği (cihaz doğrulaması)

- **Tarih:** 2026-11-26
- **Oturum:** S09
- **Commit:** `fec1cfe` (son düzeltme dalgası), `b57da03` (main'e birleştirme)
- **Ortam:** Lenovo Idea Tab Pro **TB373FU**, Android 16 (API 36), Mali-G615, panel 2944×1840. **USB 2.0**, `adb reverse` TCP (27183 video, 27184 kontrol). Host tarafı `maya-testsend` (gerçek host S07/S08'de).
- **Ham loglar:** `docs/olcumler/ekler/s09/` (`native/`, `lat60/`, `corrupt_slice/`, `corrupt_truncate/`, `cb_*.png`, `crop_*.png/.log`, `bgc*.log`).
- **Komutlar:**
  - Derleme + birim: `cd android && ./gradlew assembleDebug assembleRelease testDebugUnitTest`; native: `ctest` (serial) → 72/72. Host: ctest 72/72.
  - Cihaz testi: `./gradlew connectedDebugAndroidTest` → 4 test, 0 hata.
  - Kurulum: `./gradlew installDebug`. (Instrumented koşu debug APK'yi kaldırır; akıştan önce yeniden kurulur.)
  - Akış: `adb reverse tcp:27183 tcp:27183; adb reverse tcp:27184 tcp:27184`, sonra `maya-testsend <akış.hevc>`; log `adb logcat`, panel modu `dumpsys SurfaceFlinger`.

## Sonuç: ✅ GEÇTİ

| Çıkış ölçütü | Hedef | Ölçülen |
|---|---|---|
| Derleme + birim + connected testler | hepsi geçer | native 72/72, host 72/72, connected **4/4** |
| 60 fps uçtan uca (60 s) | ≈60 fps, drop 0 | **60.5 fps** (60–62), drop **0**, **3641 kare** |
| decode→swap p95 (R1: `render_us` = t_swap − t_decoded) | ≤ 10 ms | p95 medyan **6.3 ms**, max **7.7 ms** ✅ |
| decode süresi (60 s) | bilgi (G6: ≈10/13 ms) | p50/p95 **10.9 / 13.9 ms** |
| recv→swap p95 (60 s) | bilgi | ≈**19.9 ms** |
| Panel modu | 120 Hz | SurfaceFlinger `activeMode` **120 Hz** |
| G8 renk (GLES yolu) | 16→0, 235→255 (limited); 4 değer ayrı (full) | ✅ aşağıdaki tablo |
| G10 kırpma (GLES yolu) | SurfaceView referansıyla aynı | native **PASS (tam)**; ölçekli modlar referansla aynı; 1960×1224'te 1 px letterbox |
| Bozuk veri kurtarma | hata yok ya da kurtarma çalışır | c2.mtk bozulmayı gizliyor (hata yok). Enjeksiyonla kurtarma doğrulandı |
| Arka plan/ön plan + host yeniden başlatma | 5 döngü, çökme yok | 5/5 döngü, heap **29.2–29.4 MB** sabit |
| Tek IDR isteği, recv sayacı | recv ≈ dec | 10 s akış: `recv=600 dec=599 rend=599 drop=0`, `idr_requests=1` |

## Ölçüm ayrıntıları

### 60 fps uçtan uca
| Koşu | fps | drop | kare | render_us p95 | decode p50/p95 | recv_swap p95 | PONG rtt p50 |
|---|---|---|---|---|---|---|---|
| native, kısa (`native/`) | ≈61 | 0 | — | 2.3–2.7 ms | ≈9.0 / 10.5 ms | ≈12.5 ms | 2.1 ms |
| 60 s (`lat60/`) | 60.5 | 0 | 3641 | medyan 6.3, max 7.7 ms | 10.9 / 13.9 ms | ≈19.9 ms | 2.25 ms |
| Düzeltme sonrası 10 s | — | 0 | 600 | ≈2.4 ms | p95 ≈10.8 ms | — | — |

### G8 renk, GLES yolu (K-07)
Akışlar G8'dekilerle aynı (Y = 16 / 235 / 0 / 255). Yol: AImageReader → EGLImage → OES. Ekran görüntüsü `adb exec-out screencap`, dosyalar `cb_{limited,full}_cr{0,1}.png`.

| Koşu | Akış etiketi | CONFIG color-range ipucu | Sonuç |
|---|---|---|---|
| 1 | limited | 0 | 16→0, 235→255 ✅ |
| 2 | limited | 1 | 16→0, 235→255 ✅ (ipucu etkisiz) |
| 3 | full | 0 | 16 / 235 / 0 / 255 dört ayrı seviye ✅ |
| 4 | full | 1 | 16 / 235 / 0 / 255 dört ayrı seviye ✅ (ipucu etkisiz) |

Sonuç: bit akışındaki VUI `video_full_range_flag` belirleyici. CONFIG'teki ipucu etkisiz. **K-07 full range GLES yolunda doğrulandı.**

### G10 kırpma, GLES yolu
| Mod | Sonuç |
|---|---|
| 2944×1840 (native) | PASS, tam eşleşme (`crop_2944x1840.png`) |
| 2208×1380 | G10 SurfaceView referansıyla aynı, çöp yok |
| 1472×920 | aynı |
| 1960×1224 | aynı; üst ve alt **1 px letterbox** (en-boy 1.6013 / 1.6) |

CONFIG değişimi (`testsend` yeniden başlatma) sonrası yeniden bağlanma sorunsuz.

### Bozuk veri kurtarma
- `corrupt_slice` ve `corrupt_truncate`: c2.mtk ikisini de **gizledi**. Hata callback'i yok, `REQUEST_IDR reason=1` yok. `idr_requests` yalnız başlangıç.
- TCP bozuk veri taşımaz. Gerçek risk çözücünün `CodecException` ile düşmesi (S03: 87 koşuda 1).
- Kurtarma yolu hata enjeksiyonu ile doğrulandı (`NativeBridge.selfTestInjectError`):
  - `SELFTEST inject kind=flush recoveries=1 decoded_after=165 errors=1 decoded_pre=30`
  - `SELFTEST inject kind=recreate recoveries=1 decoded_after=165 errors=1 decoded_pre=30`
  - `SELFTEST garbage branch=concealed decoded=179 errors=0 recoveries=0 dropped=0`

### Arka plan / ön plan + host yeniden başlatma (`bgc1..5.log`)
- 5 döngü, her birinde yeni host. Akış her seferinde sürdü, çökme yok. Heap 29.2–29.4 MB.
- İlk kareye dönüş süresi ≈3 s **üst sınır** (STATS 1 s ayrıntıda). Kesin süre S10'da.
- Not: `bgc*.log` düzeltme dalgasından önce alındı (`idr_requests=2`). Düzeltme sonrası değer 1.

## Bulgular
1. **`AMediaCodec_releaseOutputBuffer`, NDK async `onOutput` callback'inin içinde çağrılırsa c2.mtk HEVC'de sonsuza kadar kilitleniyor.** Kanıt: çıkış havuzu `alloc 10, free 0`; `maxImages` 4→12 fark etmedi; `render=false` da kilitlendi; aynı çağrı ayrı iş parçacığında 180/180 kare çözdü. Çözüm (`12fa75a`): callback yalnız nesil etiketli girdiyi SPSC kuyruğa (64) koyar, bırakma/çizme decoder işçi iş parçacığında. `t_decoded` callback zamanıdır, işçiye atlama `render_us` içinde sayılır. Kuyruk dolarsa `error_pending_` (sessiz takılma yerine kurtarma).
2. **c2.mtk bit akışı bozulmasını sessizce gizliyor** (dilim bozma ve kesme). Hata sinyaline güvenilemez. Kurtarma yolu enjeksiyonla sınanır.
3. **Kısa koşular 60 s koşulardan hızlı:** decode ≈9 vs ≈11 ms, render ≈2.5 vs ≈6 ms. DVFS/ısı etkisi şüphesi. S13'te ele alınır.
4. **Kullanılan vendor anahtarları:** `low-latency=1`, `vdec-lowlatency=1`, `operating-rate=32767`. `vendor.mtk.vdec.cpu.boost` kullanılmadı (S13 değerlendirmesi).
5. **AImage zaman damgası → seq eşlemesi çalışıyor.** İz (trace) slotları seq etiketli, FIFO yedeği gerekmedi.
