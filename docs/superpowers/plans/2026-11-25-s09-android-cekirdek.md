# S09 — Android İstemci Çekirdeği: Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans. Steps use checkbox (`- [ ]`) syntax. Subagents: `model: sonnet`, `effort: medium`. **`[TABLET]` işaretli adımlar adb'de "device" görünen, ekranı açık/kilitsiz tablet ister; `[KULLANICI]` işaretli adımlar kullanıcı teyidi ister.**

**Hedef:** Tablet uygulamasının sıcak yolunu yazmak: soket → AMediaCodec (düşük gecikme) → AImageReader/AHardwareBuffer → EGLImage → GLES → SurfaceView. Ek olarak kontrol mesajları, imleç sprite'ı, 120 Hz panel seçimi ve `maya-testsend --corrupt-every`. Sonuç: `maya-testsend` + `adb reverse` ile tablette 60 fps görüntü.

**Mimari:** Kotlin kabuk (yaşam döngüsü, mod/çözücü seçimi, teşhis) + `libmayaclient.so` (C++20, NDK 27). Saf mantık (`core/*.hpp`, `net_reader.cpp`) hiçbir Android başlığı içermez ve `android/native-tests/` altında host'ta GoogleTest ile derlenip sınanır. Android'e bağlı kısımlar (`decoder`, `renderer`, `perf_hint`, `session`, `jni_bridge`) ince tutulur; kararları `core/`'dadır. İş parçacıkları: net-video (okuma+yeniden bağlanma), net-control, decoder-worker, render, (AMediaCodec ve AImageReader callback iş parçacıkları yalnızca olay işaretler).

**Teknoloji:** Kotlin (AGP 9.5.0 yerleşik Kotlin), Gradle 9.6.0, NDK 27.3.13750724, CMake 3.31.6, compileSdk/targetSdk 36, minSdk 34, JDK 21, GLES 3.0, GoogleTest (host).

**Spec:** `sessions/S09-android-istemci-cekirdegi.txt` (YAPILACAKLAR [2]–[5], YAPILMAYACAKLAR, KURALLAR, ÇIKIŞ ÖLÇÜTLERİ bağlayıcı), `karar.md` K-07, K-09, K-13, K-14, K-15…K-18, §5, G6/G8/G9/G10, `sessions/planlama.md` §3, `protocol/PROTOCOL.md`.

**Çalışma ortamı:** Ayrı git worktree, dal `s09-android`; S06 ile paralel. **Dokunulmayacak:** `host/src/{output,capture,clock}`, `host/src/common/drm_device*`. Dokunulacak host kodu yalnızca `host/tools/testsend`, `host/tools/common` (yeni dosya), `host/tools/CMakeLists.txt`, `host/tests/unit`, `host/tests/integration/roundtrip.sh`.

## Global Kısıtlar
- `applicationId` = namespace = `dev.mayamirror.client`; Kotlin paketi `dev.mayamirror.client`; native kütüphane `libmayaclient.so`. `minSdk 34`, `compileSdk 36`, `targetSdk 36`, `abiFilters arm64-v8a`, `ndkVersion "27.3.13750724"`, C++20, `-O2`, CMake argümanı `-DMAYA_PROTOCOL_DIR=${rootDir}/../protocol`. Release'te R8 (minify) açık.
- Portlar `27183` (video) / `27184` (kontrol), tablet `127.0.0.1`'e bağlanır, host dinler (`adb reverse`). Önce video, sonra kontrol soketi; yeniden bağlanma aralığı 200 ms; `TCP_NODELAY`.
- Çözücü `c2.mtk.hevc.decoder.lowlatency`, yedek `c2.mtk.hevc.decoder` (yalnızca HW, alias olmayan, `areSizeAndRateSupported(w,h,60)`). MediaFormat: `low-latency=1`, `vdec-lowlatency=1`, `operating-rate=32767` (reddedilirse `priority=0`), `max-input-size=2097152`, `color-standard=BT709(1)`, `color-transfer=SDR(3)`, `color-range` K-07'ye göre. `vendor.mtk.vdec.cpu.boost.mode.value` KULLANILMAZ (S13), `vendor.mtk.ext.vdec.vpp.*` dokunulmaz.
- Çıkış yüzeyi = `AImageReader_newWithUsage(w,h,AIMAGE_FORMAT_PRIVATE,AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,4)`; `acquireLatestImage`; EGLImage `AHardwareBuffer` başına önbellekte; `GL_TEXTURE_EXTERNAL_OES`. TextureView, SurfaceTexture, `updateTexImage` yasak (K-15).
- Sıcak yol native; kare başına heap tahsisi yok (havuz + önceden ayrılmış tamponlar). Kotlin sıcak yolda yok.
- Tabletten PC'ye dokunma/girdi **gönderilmez**. Yalnızca HELLO, PONG, STATS, REQUEST_IDR, BYE gider.
- K-14: kodlanmış P-kareleri host'ta atılmaz; istemci yalnızca çözülemeyecek kareleri (keyframe beklerken) atar ve sayar. Çözücü hatasında `flush` + `REQUEST_IDR` (reason 1); CONFIG değişiminde yeniden kurulum + reason 3; surface dönüşünde reason 2.
- Panel: `preferredDisplayModeId` ile panel çözünürlüğünde 120 Hz (±0.5), yoksa 60 Hz; 144 asla. `setFrameRate(60, FIXED_SOURCE)` yalnızca ipucu (G9).
- Android-bağımsız mantık için TDD; JNI/EGL/MediaCodec kodu cihazda doğrulanır. Kod, tanımlayıcı, test adı, commit İngilizce; belgeler Türkçe.
- Commit görev başına; mesaj sonu: oturumun sistem hatırlatmasındaki `Co-Authored-By:` satırı (ör. `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`).
- Sistem ayarlarına (kernel parametresi, `/etc`, sysfs) dokunulmaz. adb yalnızca `~/Android/Sdk/platform-tools/adb`.
- `karar.md` tek doğru kaynaktır: karar değişirse önce `karar.md` (ilgili K-xx + §13), sonra kod.

## İnceleme Odağı
1. **Çözücü hatası/CodecException** (S03'te 1/87): kurtarma `flush`/yeniden kur + `REQUEST_IDR` reason 1; tek hatada panik yok, 3 hatada yeniden kurulum, IDR istekleri hız sınırlı, keyframe gelene dek P-kareleri atılır. Testler: `Recovery.*` (Görev 6), `--corrupt-every` ile cihazda (Görev 11).
2. **Havuz slotundan büyük AU** (2 MiB üstü) ve havuz tükenmesi: taşma yok; büyük AU protokol hatası olarak bağlantıyı kapatır, havuz boşken okuyucu bloklanır (TCP geri basıncı), kare kaybı/yer değiştirme yok. Testler: `NetReader.OversizeAuIsProtocolError`, `NetReader.BackpressureWhenPoolExhausted`.
3. **Host yok / `adb reverse` kabul edip hemen EOF / host yeniden başlar:** 200 ms aralıkla yeniden dener, çökmez, `stop()` hızlı döner. Testler: `NetReader.RetriesWhileNoServer`, `.ReconnectsAfterServerClose`, `.StopIsPromptAndIdempotent`.
4. **Yaşam döngüsü:** arka plan/ön plan, `surfaceDestroyed` sırasında uçuştaki kareler, çift `start`/`stop`, surface `start`'tan önce gelmesi, oturum ortası CONFIG (boyut) değişimi. Cihaz adımları Görev 8 ve 11; saf kısım `Config.*`, `Recovery.NeedKeyDiscardsUntilKeyframe`.
5. **Bozuk/yalancı kontrol payload'ları:** kısa CONFIG (BYE internal), `CURSOR_SHAPE` boyut uyuşmazlığı veya devasa `w*h`, `n_*` sınırları. Testler: `ControlClient.ShortConfigSendsByeInternal`, `ValidateCursorShape.*`, `BuildHello.ClampsAndTerminates`.

---

## Dosya Yapısı
```
android/
  .gitignore                      build/ .gradle/ local.properties .cxx/ + !app/src/androidTest/assets/*.hevc
  settings.gradle.kts gradle.properties gradlew gradlew.bat gradle/wrapper/   (spike'tan kopya)
  app/build.gradle.kts  app/proguard-rules.pro
  app/src/main/AndroidManifest.xml
  app/src/main/kotlin/dev/mayamirror/client/
    MainActivity.kt NativeBridge.kt DisplayModeSelector.kt DecoderSelector.kt
    CapsCollector.kt HelloJson.kt DiagnosticsActivity.kt
  app/src/main/cpp/
    CMakeLists.txt  jni_bridge.cpp  session.{hpp,cpp}  net_reader.{hpp,cpp}
    control_client.{hpp,cpp}  decoder.{hpp,cpp}  renderer.{hpp,cpp}  perf_hint.{hpp,cpp}  log.hpp
    core/  (Android'siz, host'ta test edilir)
      clock.hpp event.hpp spsc_queue.hpp au_pool.hpp latency_window.hpp stats.hpp
      hello_caps.hpp  decoder_policy.hpp  view_math.hpp
  app/src/test/kotlin/dev/mayamirror/client/{DisplayModeSelectorTest,DecoderSelectorTest,HelloJsonTest}.kt
  app/src/test/resources/hello_caps_golden.json         (Kotlin ve native-tests ortak)
  app/src/androidTest/kotlin/dev/mayamirror/client/{DecodeInstrumentedTest,AnnexBSplitter}.kt
  app/src/androidTest/assets/test_1472x920.hevc          (= host/tests/data/short_1472x920.hevc, 773 KB)
  native-tests/CMakeLists.txt  native-tests/tests/*.cpp
host/tools/common/corrupt.{hpp,cpp}  host/tests/unit/test_corrupt.cpp   (Görev 9)
```

## Ara Yüz Sözleşmesi (isimler görevler arası sabittir)

`namespace maya::client` (core/ ve native). Ortak türler:
```cpp
struct AuSlot { uint8_t* data; uint32_t cap; uint32_t size; uint32_t seq; uint32_t flags;
                uint64_t t_capture_us; uint64_t t_recv_us; };            // core/au_pool.hpp
using AuQueue = SpscQueue<AuSlot*, 4>;                                   // core/spsc_queue.hpp
class Event { void signal() noexcept; bool wait_for_ms(int ms) noexcept; };  // futex, core/event.hpp
inline uint64_t now_us() noexcept;                                       // CLOCK_MONOTONIC, core/clock.hpp
struct ControlTx { virtual bool send(uint8_t type, std::span<const uint8_t> payload) = 0; };
struct NetCallbacks { virtual void on_connected() = 0;                   // her iki soket bağlandı
                      virtual void on_control_message(const proto::MessageView&) = 0;
                      virtual void on_tick(uint64_t now_us) = 0;         // kontrol iş parçacığı, ≤100 ms
                      virtual void on_disconnected() = 0; };
struct HelloCaps { uint16_t android_api, panel_w, panel_h, panel_ppi_x10;
                   std::array<uint16_t,8> refresh_x100; uint8_t n_refresh;
                   std::array<MayaCodecCap,8> codecs; uint8_t n_codecs;
                   std::string decoder, decoder_fallback; };             // core/hello_caps.hpp
```
HELLO JSON şeması (Kotlin `HelloJson.build` üretir, native `parse_hello_caps` okur; altın dosya `hello_caps_golden.json`):
```json
{"proto":1,"android_api":36,"panel_w":2944,"panel_h":1840,"panel_ppi_x10":2730,
 "refresh_x100":[14400,12000,6000,3000],
 "codecs":[{"fourcc":"hvc1","max_w":4096,"max_h":2176,"flags":3}],
 "decoder":"c2.mtk.hevc.decoder.lowlatency","decoder_fallback":"c2.mtk.hevc.decoder"}
```
Log etiketi `MAYACLIENT`. STATS satırı (logcat, 1 s'de bir):
`STATS recv=N dec=N rend=N drop=N decode_us p50/p95=A/B render_us p50/p95=C/D recv_swap_us p95=E mode=WxH@Hz`.
Tanımlar: `decode_us = t_decoded − t_recv`, `render_us = t_swap − t_decoded` (**"decode→swap" ölçütü `render_us_p95`'tir**; G6'ya göre decode tek başına p95 ≈13 ms'dir, ≤10 ms olamaz), `recv_swap_us = t_swap − t_recv` bilgi amaçlı.

---

### Görev 1: Gradle iskeleti + native CMake + native-tests iskeleti

**Files:**
- Create: `android/.gitignore`, `android/settings.gradle.kts`, `android/gradle.properties`, `android/gradlew`, `android/gradlew.bat`, `android/gradle/wrapper/*` (hepsi `spikes/S03-probe-app/`'ten kopya; `rootProject.name = "maya-client"`), `android/app/build.gradle.kts`, `android/app/proguard-rules.pro`, `android/app/src/main/AndroidManifest.xml`, `android/app/src/main/cpp/CMakeLists.txt`, `android/app/src/main/cpp/jni_bridge.cpp` (yalnızca `JNI_OnLoad` + log), `android/app/src/main/cpp/log.hpp`, `android/native-tests/CMakeLists.txt`, `android/native-tests/tests/smoke_test.cpp`
- Kopya (ignored, commit'lenmez): `android/local.properties` ← `spikes/S03-probe-app/local.properties`

**Interfaces:**
- Produces: `log.hpp` içinde `MAYA_LOGI/W/E(fmt, ...)` (Android'de `__android_log_print` etiketi `MAYACLIENT`, host'ta `fprintf(stderr)`); native CMake `file(GLOB CONFIGURE_DEPENDS *.cpp)` kullanır (sonraki görevler CMake'e dokunmaz); native-tests CMake `tests/*_test.cpp` glob'lar, `../app/src/main/cpp/core`, `../app/src/main/cpp` ve `${MAYA_PROTOCOL_DIR:-../../protocol}` include eder, `net_reader.cpp`/`control_client.cpp` varsa hedefe ekler (Görev 4 ve 5), `GTest::gtest_main`, `MAYA_GOLDEN_DIR` tanımı = `app/src/test/resources`.

- [ ] **Step 1: Failing test.** `smoke_test.cpp`: `TEST(Smoke, ProtoHeaderSize) { EXPECT_EQ(sizeof(MayaMsgHeader), 24u); EXPECT_EQ(MAYA_PORT_VIDEO, 27183u); }`
- [ ] **Step 2:** `cmake -S android/native-tests -B android/native-tests/build -G Ninja && cmake --build android/native-tests/build` — CMake/include yokken FAIL.
- [ ] **Step 3: Native-tests CMake'ini ve native `CMakeLists.txt`'i yaz.** `app/build.gradle.kts` değerleri Global Kısıtlar'dan. `-Wall -Wextra -Werror` (Wconversion yok), `ANDROID_STL=c++_static`, link: `log android mediandk nativewindow EGL GLESv3`. Plugin yalnızca `com.android.application` (yerleşik Kotlin, spike'taki gibi). Bağımlılıklar için kararlı sürümleri Context7/Maven'dan doğrula ("latest" yazma): `androidx.core:core-ktx` (WindowInsetsControllerCompat), `testImplementation junit:junit:4.13.2` + `org.json:json`, `androidTestImplementation androidx.test.ext:junit`, `androidx.test:runner`. Manifest: `INTERNET`; `MainActivity` (`screenOrientation="landscape"`, `configChanges="orientation|screenSize|smallestScreenSize|screenLayout|keyboardHidden"`, tam ekran tema, LAUNCHER) ve `DiagnosticsActivity` (ikinci LAUNCHER girişi, etiket "Maya Diagnostics"); `android:allowBackup="false"`. `proguard-rules.pro`: `-keepclasseswithmembernames class * { native <methods>; }`. `.gitignore`: `build/`, `.gradle/`, `local.properties`, `.cxx/`, `!app/src/androidTest/assets/*.hevc` (kök `.gitignore` `*.hevc`'i yok sayar; iç dosya negasyonu kazanır).
- [ ] **Step 4:** native-tests: `ctest --test-dir android/native-tests/build --output-on-failure` → `Smoke.ProtoHeaderSize` PASS.
- [ ] **Step 5:** `cd android && ./gradlew assembleDebug` → `BUILD SUCCESSFUL`; `unzip -l app/build/outputs/apk/debug/app-debug.apk | grep lib/arm64-v8a/libmayaclient.so` bir satır verir. (MainActivity/DiagnosticsActivity sınıfları henüz yok: manifest girişleri için Görev 1'de boş iskelet `MainActivity.kt` ve `DiagnosticsActivity.kt` (yalnızca `Activity` alt sınıfı) eklenir; Görev 8 doldurur.)
- [ ] **Step 6:** `git check-ignore -v android/app/build android/local.properties` ikisini de gösterir; `git status` temiz kalan ignored dosyaları göstermez.
- [ ] **Step 7: Commit**
```bash
git add android/ && git commit -m "build(android): add Gradle/NDK skeleton, native-tests and ignore rules"
```

---

### Görev 2: `DisplayModeSelector` (TDD, JVM)

**Files:** Create `android/app/src/main/kotlin/dev/mayamirror/client/DisplayModeSelector.kt`, Test `android/app/src/test/kotlin/dev/mayamirror/client/DisplayModeSelectorTest.kt`

**Interfaces:**
- Produces: `data class ModeInfo(val id: Int, val w: Int, val h: Int, val refreshHz: Float)`; `object DisplayModeSelector { fun select(modes: List<ModeInfo>, panelW: Int, panelH: Int): ModeInfo? }`. Çözünürlük eşleşmesi yönden bağımsızdır (G9: modlar doğal dikey 1840×2944 listelenir, uygulama 2944×1840 ister).

- [ ] **Step 1: Failing testler** (G9'daki gerçek modlar: id1=144, id2=120, id3=60, id4=30; hepsi 1840×2944):
  - `selects120WhenPresent`: panel 2944×1840 → `id == 2`.
  - `falls back to 60 when no 120`: 144/60/30 → `id == 3`.
  - `never selects 144`: yalnızca 144 ve 30 → `null`.
  - `ignores other resolutions`: 120 Hz ama 1920×1200 → 60 Hz panel modunu seçer, yoksa `null`.
  - `matches portrait-listed modes for landscape panel`: (1840×2944 listeli, panel 2944×1840) → seçilir.
  - `tolerates 119_88`: `refreshHz = 119.88f` → 120 sayılır (±0.5).
  - `picks lowest id among equal candidates`.
- [ ] **Step 2:** `cd android && ./gradlew :app:testDebugUnitTest --tests '*DisplayModeSelectorTest'` → FAIL (derlenmez).
- [ ] **Step 3: Uygula.** Önce |hz−120| ≤ 0.5, yoksa |hz−60| ≤ 0.5; filtre: `(w==panelW&&h==panelH)||(w==panelH&&h==panelW)`; eşitlikte en küçük id.
- [ ] **Step 4:** aynı komut → PASS.
- [ ] **Step 5: Commit** `feat(android): add DisplayModeSelector (120 Hz preferred, 60 Hz fallback)`

---

### Görev 3: `DecoderSelector` + `CapsCollector` + `HelloJson` (TDD, JVM)

**Files:** Create `DecoderSelector.kt`, `CapsCollector.kt`, `HelloJson.kt` (aynı paket), `app/src/test/resources/hello_caps_golden.json` (yukarıdaki şema örneği, ham dosya); Test `DecoderSelectorTest.kt`, `HelloJsonTest.kt`

**Interfaces:**
- Produces:
  - `data class CodecInfo(val name: String, val mimes: Set<String>, val isHardware: Boolean, val isAlias: Boolean, val lowLatencyFeature: Boolean, val supports: (mime: String, w: Int, h: Int, fps: Double) -> Boolean)`
  - `object DecoderSelector { fun selectAll(caps: List<CodecInfo>, mime: String, w: Int, h: Int): List<CodecInfo>; fun select(caps, mime, w, h): CodecInfo? = selectAll(...).firstOrNull() }` — süzgeç: mime, HW, alias değil, `supports(mime,w,h,60.0)`; sıralama: `lowLatencyFeature` önce, sonra ad sırası. (Native taraf `select` + ikinci eleman ile yedek adı alır.)
  - `data class CapsReport(androidApi: Int, panelW: Int, panelH: Int, panelPpiX10: Int, modes: List<ModeInfo>, codecs: List<CodecInfo>, selected: List<CodecInfo>)`; `object HelloJson { fun build(r: CapsReport): String }` (şema yukarıda; `refresh_x100` = panel çözünürlüğündeki modların `round(hz*100)` değerleri, azalan, tekil; `codecs` = hvc1/av01/avc1 için seçilebilen HW çözücünün max boyutu ve `flags` (NATIVE60=1 eğer 2944×1840@60 destekli, LOW_LATENCY=2)).
  - `object CapsCollector { fun collect(display: Display, metrics: DisplayMetrics): CapsReport }` (Android bağımlı: `MediaCodecList(REGULAR_CODECS)`, `videoCapabilities.areSizeAndRateSupported`, `FEATURE_LowLatency`; S03 `Caps.kt` mantığı yeniden kullanılır, vendor parametre dökümü Diagnostics'e ait).

- [ ] **Step 1: Failing testler.** `DecoderSelectorTest` (G6 tablosu): `prefers lowlatency component` → `["c2.mtk.hevc.decoder.lowlatency","c2.mtk.hevc.decoder"]` sırası; `excludes software c2.android.hevc.decoder`; `excludes aliases`; `returns null when size/rate unsupported`; `filters by mime` (av01 isteği hevc'yi döndürmez); `falls back to plain component when lowlatency absent`. `HelloJsonTest`: `build matches golden` (G6/G9 değerleriyle kurulan `CapsReport` → çıktı altın dosyaya eşit; `org.json` ile yapısal karşılaştırma), `refresh list only at panel resolution`, `omits codec without hardware decoder`.
- [ ] **Step 2:** `./gradlew :app:testDebugUnitTest --tests '*DecoderSelectorTest' --tests '*HelloJsonTest'` → FAIL.
- [ ] **Step 3:** Uygula (`CapsCollector` JVM'de test edilmez, yalnızca derlenir).
- [ ] **Step 4:** testler PASS; `./gradlew assembleDebug` yeşil.
- [ ] **Step 5: Commit** `feat(android): add DecoderSelector, CapsCollector and HELLO caps JSON`

---

### Görev 4: Çekirdek kapları + `net_reader` (TDD, host'ta GoogleTest)

**Files:** Create `core/{clock,event,spsc_queue,au_pool}.hpp`, `net_reader.{hpp,cpp}`; Test `native-tests/tests/{containers_test,net_reader_test}.cpp` (+ test içi yardımcı: loopback sunucu)

**Interfaces:**
- Consumes: `proto::StreamReassembler` (`write_area()/commit()/next()`), `MayaMsgHeader` kodlama (`proto::encode_header`).
- Produces:
  - `template<class T, size_t N> class SpscQueue { bool try_push(const T&); bool try_pop(T&); }` (N ikinin kuvveti, sayaçlı, tam N kapasite).
  - `class AuPool { AuPool(size_t count, size_t slot_bytes); AuSlot* try_acquire(); AuSlot* acquire_wait(int timeout_ms); void release(AuSlot*) }`. Tek büyük `unique_ptr<uint8_t[]>` yığını, kurucuda ayrılır; boş liste `SpscQueue<AuSlot*,4>` (tüketici: okuyucu, üretici: tek bir "bırakan" iş parçacığı — decoder-worker; `stop` sırasında join sonrası oturum iş parçacığı).
  - `struct NetConfig { uint16_t video_port=27183, control_port=27184; int retry_ms=200; }`
  - `class NetReader : public ControlTx { NetReader(AuPool&, AuQueue&, Event& au_ready, NetCallbacks&, NetConfig); void start(); void stop() /*idempotent, join*/; bool send(uint8_t type, std::span<const uint8_t> payload) override; /* mutex'li, kontrol seq 0'dan, bağlantı başına sıfırlanır */ std::atomic<uint64_t> aus_received, seq_gaps; }`.

- [ ] **Step 1: Failing testler** (tümü `127.0.0.1`, test portları 37283/37284, `NetConfig` ile verilir):
  - `SpscQueue.PushPopOrderAndCapacity`: N=4'te 4 push true, 5. false; pop FIFO; boşta false.
  - `SpscQueue.TwoThreadsNoLossNoReorder`: 100000 `int`.
  - `Event.SignalBeforeWaitDoesNotBlock`, `Event.WaitTimesOut` (20 ms bekler, false, ≥15 ms), `Event.SignalWakesWaiter`.
  - `AuPool.AcquireReleaseCycle`: 4×2 MiB; 4 farklı non-null, bindirmesiz; 5. `try_acquire` null; `release` sonrası yeniden alınır; `cap == 2097152`.
  - `NetReader.DeliversAusInOrder`: sunucu 10 `VIDEO_AU` (seq 0..9, flags `KEYFRAME|CODEC_CONFIG` ilkinde, değişken boyut, desen payload) yollar → kuyruktan alınan slotlarda `seq/size/flags/t_capture_us/data` birebir, `t_recv_us` > 0 ve azalmayan.
  - `NetReader.ControlMessagesAndSend`: sunucu `PING` yollar → `on_control_message` tipi 0x30; `send(MAYA_MSG_PONG, ...)` çağrısı sunucuda seq 0, sonra 1 ile görülür; `on_connected` her iki soket bağlanınca bir kez.
  - `NetReader.ReconnectsAfterServerClose`: sunucu ikisini de kapatır, 2 s içinde yeniden kabul eder → sırayla `on_disconnected`, ikinci `on_connected`.
  - `NetReader.RetriesWhileNoServer`: `start()` önce, sunucu 500 ms sonra → 1.5 s içinde bağlanır.
  - `NetReader.OversizeAuIsProtocolError`: `VIDEO_AU len = 2097153` → `on_disconnected`, çökme yok, sonraki oturum çalışır (`BadHeader`/`PayloadTooLarge`/`ScratchTooSmall` aynı yoldan).
  - `NetReader.BackpressureWhenPoolExhausted`: havuz 4, kuyruk 4; sunucu 6 AU yollar, tüketen yok → 4'ten sonrası gelmez; bir slot pop+release edilince 5. gelir; kayıp/yer değiştirme yok.
  - `NetReader.StopIsPromptAndIdempotent`: recv'de bloklu `stop()` < 500 ms; ikinci `stop()` zararsız.
- [ ] **Step 2:** `ctest --test-dir android/native-tests/build -R 'Spsc|Event|AuPool|NetReader'` → FAIL.
- [ ] **Step 3: Uygula.** `Event` Linux `futex(FUTEX_WAIT/WAKE_PRIVATE)` (sayaç + zaman aşımı). `NetReader` bir gözetmen iş parçacığı: video soketine bağlan → kontrol soketine bağlan → `on_connected()` → kontrol okuyucu iş parçacığını başlat (`poll` 100 ms, her turda `on_tick`) → video okumayı satır içi sürdür; herhangi bir hata/EOF'ta iki soket `shutdown`, kontrol iş parçacığı join, `on_disconnected()`, `retry_ms` bekle. (**`adb reverse` host yokken bağlantıyı kabul edip hemen EOF verir** — EOF da aynı yeniden deneme yoluna girer.) Video yolu: `recv` doğrudan `write_area()`'ya; `VIDEO_AU` tamamlanınca `t_recv_us = now_us()` (recv dönüşünden hemen sonra), `acquire_wait(50)` döngüsü (çalışırken; havuz boşsa bloklama = TCP geri basıncı), tek `memcpy`, `AuQueue::try_push` (pool ≤ kuyruk olduğundan başarısız olamaz), `au_ready.signal()`. Reassembler scratch'i 4 MiB (`MAYA_HEADER_SIZE` + 2 MiB üstü pay). `len > slot.cap` → protokol hatası. `seq` sıçraması `seq_gaps` sayar ve loglar. Video iş parçacığına `setpriority(PRIO_PROCESS, gettid(), -8)` (başarısızlık yalnızca log).
- [ ] **Step 4:** aynı ctest → PASS (`-j` ile 3 kez koş, kararlılık).
- [ ] **Step 5: Commit** `feat(android): add SPSC queue, AU pool and net_reader with reconnect`

---

### Görev 5: `control_client` + HELLO/JSON, istatistik yapıları (TDD, host'ta)

**Files:** Create `core/{hello_caps,latency_window,stats}.hpp`, `control_client.{hpp,cpp}`; Test `native-tests/tests/{hello_caps_test,stats_test,control_client_test}.cpp`

**Interfaces:**
- Consumes: `ControlTx`, `NetCallbacks` (Görev 4), altın dosya (`MAYA_GOLDEN_DIR/hello_caps_golden.json`).
- Produces:
  - `bool parse_hello_caps(std::string_view json, HelloCaps& out)` (şemaya özel, bağımlılıksız mini ayrıştırıcı; eksik zorunlu alan → false); `MayaHello build_hello(const HelloCaps&)`; `MayaPong make_pong(const MayaPing&, uint64_t t1, uint64_t t2)`; `bool validate_cursor_shape(std::span<const uint8_t> payload)` (`>=12`, `w,h` ∈ [1,256], `size == 12 + w*h*4`).
  - `class LatencyWindow { void add(uint32_t us); uint32_t p50() const; uint32_t p95() const; }` (son 64 örnek, `atomic<uint32_t>` halka, en yakın sıra: `ceil(p*n)-1`, boşta 0; yazıcı tek iş parçacığı, okuyucu başka).
  - `class FrameSampleRing { void push(const MayaFrameSample&); uint32_t snapshot(MayaFrameSample out[32]) const; }`.
  - `struct Stats { std::atomic<uint32_t> recv, decoded, rendered, dropped; LatencyWindow decode_us, render_us, recv_swap_us; FrameSampleRing samples; FrameTrace trace[64] /* seq&63 → t_recv, t_decoded */; void snapshot(MayaStats&, uint32_t interval_ms) const; }`.
  - `struct ConfigListener { virtual void on_config(const MayaConfig&) = 0; }`, `struct CursorSink { virtual void on_cursor_shape(const MayaCursorShape&, std::span<const uint8_t> argb) = 0; virtual void on_cursor_pos(const MayaCursorPos&) = 0; }`.
  - `class ControlClient : public NetCallbacks { ControlClient(ControlTx&, Stats&, ConfigListener&, CursorSink&, std::string caps_json, uint64_t(*clock)() = now_us); void request_idr(uint32_t reason); void send_bye(uint32_t reason); }` — `on_connected`: parse + HELLO; `PING`→`PONG` (t1 = mesaj işleme anı, t2 gönderimden hemen önce); `CONFIG` (kısa payload → `BYE(INTERNAL)`); `CURSOR_*`; `on_tick`: ≥1000 ms ise STATS gönder ve logcat satırı yaz; host `BYE` → log.

- [ ] **Step 1: Failing testler:**
  - `HelloCaps.ParsesGolden`: `android_api 36, panel 2944×1840, ppi_x10 2730, refresh_x100 {14400,12000,6000,3000}, n_codecs 1, codecs[0] = {MAYA_FOURCC_HEVC, 4096, 2176, 3}`, `decoder`/`decoder_fallback` adları. `HelloCaps.RejectsMalformed` (kesik JSON, `panel_w` eksik → false).
  - `BuildHello.ClampsAndTerminates`: 12 refresh → `n_refresh 8`; 10 codec → 8; 100 karakterlik ad → `decoder_name[63]==0`, `strlen==63`; `proto_version==1`, `sizeof==188`, doldurulmayan alanlar 0.
  - `MakePong.CopiesT0`. `ValidateCursorShape.*`: geçerli 2×2 (12+16); uzunluk uyuşmazlığı; `w=0`; `w=257`; payload < 12 → hepsi false (ilki true).
  - `LatencyWindow.NearestRank`: 1..100 eklenir (pencere 37..100) → `p50==68`, `p95==97`; `.Empty` → 0.
  - `FrameSampleRing.KeepsLast32InOrder`: 40 push → `n==32`, ilk `seq==8`, son `39`.
  - `Stats.SnapshotFillsMayaStats`: sayaçlar ve pencereler `MayaStats` alanlarına, `n_samples ≤ 32`, `interval_ms` aynen.
  - `ControlClient.SendsHelloOnConnect` (sahte `ControlTx` payload'u yakalar: tip 0x01, `MayaHello` içeriği), `.PingGetsPong` (t0 aynen, t1≤t2), `.ShortConfigSendsByeInternal` (tip 0x7F, reason 2), `.ConfigForwardedToListener`, `.StatsEvery1s` (sahte saat: 999 ms'de 0, 1000 ms'de 1 STATS, sonraki 1999'da yok), `.MalformedCursorShapeIgnored`, `.RequestIdrSendsReason`.
- [ ] **Step 2:** `ctest -R 'HelloCaps|BuildHello|MakePong|ValidateCursor|LatencyWindow|FrameSample|Stats|ControlClient'` → FAIL.
- [ ] **Step 3: Uygula.** Mesaj yazımı `proto::write_payload` + `ControlTx::send`; `Stats::snapshot` yalnızca okur (hot yol yazıcıları kilitsiz). STATS satırı biçimi yukarıdaki.
- [ ] **Step 4:** PASS.
- [ ] **Step 5: Commit** `feat(android): add control_client, HELLO caps parser and stats`

---

### Görev 6: `decoder` (async AMediaCodec, kurtarma)

**Files:** Create `core/decoder_policy.hpp`, `decoder.{hpp,cpp}`; Test `native-tests/tests/decoder_policy_test.cpp`

**Interfaces:**
- Consumes: `AuPool`, `AuQueue`, `Event`, `Stats` (trace `t_recv` okunur, `t_decoded` yazılır), `ControlClient::request_idr` (arayüz `DecoderEvents`).
- Produces (core, host'ta test edilir):
  - `int32_t android_color_range(uint8_t proto_range)` → 1→1 (FULL), 0→2 (LIMITED), diğer→1.
  - `bool config_requires_rebuild(const MayaConfig& a, const MayaConfig& b)` → `enc_w/enc_h/codec_fourcc/color_range/color_standard` farkı true; `session_id`, `logical_*`, `scale_filter_hint`, `link_class` tek başına false.
  - `class RecoveryPolicy { enum class Action { None, Flush, Recreate }; Action on_error(uint64_t now_us, bool fatal); bool should_request_idr(uint64_t now_us); bool allow_au(bool keyframe); bool need_key() const; void reset_for_start(); }` — başlangıçta `need_key`; `on_error`: fatal → `Recreate`, değilse `Flush`; 2 s içinde 3. hata → `Recreate`; her hatada `need_key=true`; `should_request_idr`: son istekten ≥200 ms geçtiyse true (ve zamanı tazeler), `need_key` sürerken 1000 ms'de bir yeniden hatırlatır; `allow_au`: `need_key` iken keyframe değilse false, keyframe ise `need_key=false` yapıp true.
- Produces (Android): `struct DecoderParams { std::string name, fallback_name; uint16_t w, h; uint8_t color_range; }`; `struct DecoderEvents { virtual void on_decoder_idr_needed(uint32_t reason) = 0; }`; `class Decoder { Decoder(AuPool&, AuQueue&, Event& au_ready, Stats&, DecoderEvents&); bool start(const DecoderParams&, ANativeWindow* out_window); void stop() /*idempotent*/; void drain_queue(); std::atomic<uint32_t> errors, recoveries; }`.

- [ ] **Step 1: Failing testler:** `Recovery.StartupRequiresKeyframe`; `.FirstErrorFlushes` (non-fatal → `Flush`, `need_key`); `.FatalRecreates`; `.ThreeErrorsIn2sEscalate` (3. hata `Recreate`; 2 s sonra sayaç sıfır); `.IdrRequestRateLimited` (t=0 true, 100 ms false, 200 ms true); `.IdrReminderWhileWaitingKey` (1000 ms sonra tekrar true); `.NeedKeyDiscardsUntilKeyframe` (P false, P false, IDR true ve ardından P true); `ColorRange.MapsToAndroidConstants` (1→1, 0→2, 9→1); `Config.RebuildOnSizeCodecRangeChange` (yalnızca `session_id` veya `logical_*` farkı → false; `enc_w`, `codec_fourcc`, `color_range` farkı → true).
- [ ] **Step 2:** `ctest -R 'Recovery|ColorRange|Config'` → FAIL.
- [ ] **Step 3: `core/decoder_policy.hpp`'i uygula** → PASS.
- [ ] **Step 4: `decoder.cpp`'i yaz.** Ad doğrulama sırası: `name` → `fallback_name`; `AMediaCodec_createCodecByName`; `AMediaCodec_setAsyncNotifyCallback` **`configure`'dan önce** (imza: `onAsyncInputAvailable(codec,userdata,index)`, `onAsyncOutputAvailable(codec,userdata,index,AMediaCodecBufferInfo*)`, `onAsyncFormatChanged`, `onAsyncError(codec,userdata,media_status_t,int32_t actionCode,const char*)` — Context7 ile doğrula). `AMediaFormat`: yalnızca Global Kısıtlar'daki anahtarlar, anahtar adları sabit string ("low-latency", "vdec-lowlatency", "operating-rate", "max-input-size", "color-standard", "color-range", "color-transfer"); `configure(codec, fmt, out_window, nullptr, 0)` reddedilirse sırayla: aynı ad + `priority=0` (operating-rate yok), sonra yedek ad. CSD yok (host IDR'de VPS/SPS/PPS'i in-band yollar; AU olduğu gibi `queueInputBuffer`, `pts = seq`, `flags = 0`). İş bölümü: callback'ler yalnızca olay işler — input callback boş giriş indeksini `SpscQueue<int32_t,32>`'ye koyar ve `Event` işaretler; output callback `t_decoded_us = now_us()` (**`releaseOutputBuffer(idx, true)` döndükten sonra**, `trace[pts & 63]`'e) yazar ve render=true bırakır; error callback hata bilgisini atomik bırakır ve işaretler. `decoder-worker` iş parçacığı: hata varsa `RecoveryPolicy::on_error` → `Flush` (`AMediaCodec_flush` **ardından `AMediaCodec_start`**, async modda zorunlu; giriş indeks kuyruğu sıfırlanır) veya `Recreate` (stop+delete, aynı pencereyle yeniden kur), `on_decoder_idr_needed(1)`; sonra `while (boş giriş && kuyruk dolu)`: AU pop → `allow_au` yoksa slot'u bırak + `Stats::dropped++` → `getInputBuffer` kapasite kontrolü (`size ≤ cap`) → `memcpy` → `queueInputBuffer` → slot'u bırak (**tek bırakan iş parçacığı bu**). `should_request_idr` ile hatırlatma. `stop()`: iş parçacığını durdur/join, `AMediaCodec_stop` + `delete`, kuyruğu `drain_queue()` ile boşalt (slotları bırak). İş parçacığına `perf_hint` Görev 8'de bağlanır.
- [ ] **Step 5:** `./gradlew assembleDebug` yeşil (Android derlemesi); `ctest` tamamı PASS.
- [ ] **Step 6: Commit** `feat(android): add async HEVC decoder with recovery policy`

---

### Görev 7: `renderer` (EGL, AImageReader, OES, imleç)

**Files:** Create `core/view_math.hpp`, `renderer.{hpp,cpp}`; Test `native-tests/tests/view_math_test.cpp`

**Interfaces:**
- Produces (core):
  - `struct Rect { int x, y, w, h; }`, `Rect aspect_fit(int src_w, int src_h, int dst_w, int dst_h)`; `bool is_one_to_one(int src_w, int src_h, Rect r)`.
  - `struct Uv { float u0, v0, u1, v1; }`, `Uv crop_to_uv(int cl, int ct, int cr, int cb, int buf_w, int buf_h)` — sınır tamponunda olan kenar için içeri çekme yok; kırpma tamponun **içinde** kalan kenarlarda (sağ/alt: `cr<buf_w`, `cb<buf_h`; sol/üst: `>0`) yarım texel içeri çekilir (bilinear taşmasını önler). `AImage_getCropRect` zorunludur: MTK tamponları hizalı (örn. 2240×1392) gelir, görünür alan 2208×1380'dir (G10, G11).
  - `Rect cursor_rect(const MayaCursorPos&, int w, int h, int hot_x, int hot_y, int logical_w, int logical_h, Rect fit)` (piksel, viewport içi; `visible==0` → `{0,0,0,0}`); `void argb_to_rgba(std::span<const uint8_t> argb, std::span<uint8_t> rgba)` (bellekte B,G,R,A → R,G,B,A).
- Produces (Android): `class Renderer { Renderer(Stats&); bool start(); void stop(); ANativeWindow* prepare_reader(uint16_t w, uint16_t h) /*render iş parçacığında kurar, senkron döner; öncekini ve EGLImage önbelleğini yok eder*/; void set_surface(ANativeWindow*) /*null = bırak; EGL yüzeyi bırakılana dek SENKRON*/; void set_logical(uint16_t w, uint16_t h); on_cursor_shape/on_cursor_pos (CursorSink); }`.

- [ ] **Step 1: Failing testler:**
  - `AspectFit.SameAspectFillsDst`: `(2944,1840,2944,1840) → {0,0,2944,1840}`; `.Pillarbox`: `(1472,920)` → 1920×1080: `{96,0,1728,1080}`; `.Letterbox`: `(1600,1000)` → 1600×1200: `{0,100,1600,1000}`; `.IsOneToOne`.
  - `CropToUv.NoCrop`: `(0,0,2944,1840, buf 2944×1840) → {0,0,1,1}`; `.InsetsHalfTexelOnInteriorEdges`: `(0,0,2208,1380, buf 2240×1392) → u0=0, v0=0, u1=(2208−0.5)/2240, v1=(1380−0.5)/1392` (`EXPECT_FLOAT_EQ`).
  - `CursorRect.NativeScaleAndHotspot`: shape 32×32 hot (4,4), pos (100,200), logical 2944×1840, fit tam ekran → `{96,196,32,32}`; `.ScaledByFit`: fit `{0,0,1472,920}`, aynı girdi → `{48,98,16,16}`; `.InvisibleIsEmpty`.
  - `CursorSprite.ArgbToRgba`: `{0x10,0x20,0x30,0x40} → {0x30,0x20,0x10,0x40}`.
- [ ] **Step 2:** `ctest -R 'AspectFit|CropToUv|CursorRect|CursorSprite'` → FAIL; **Step 3:** `core/view_math.hpp` → PASS.
- [ ] **Step 4: `renderer.cpp`.** Render iş parçacığı EGL/GLES3 bağlamını sahiplenir; komutlar (prepare/surface/cursor) mutex+condvar ile (soğuk yol), bekleme `Event` (yeni görüntü | imleç kirli | komut | durdur). Ayrıntılar:
  - EGL: `eglChooseConfig` (RGBA8888, ES3, WINDOW), `eglSwapInterval(0)`; uzantı denetimi (log): `EGL_ANDROID_get_native_client_buffer`, `EGL_KHR_image_base`, `EGL_ANDROID_native_fence_sync`, `GL_OES_EGL_image_external_essl3` (yoksa `GL_OES_EGL_image_external` + GLSL 100 yedek shader). `eglGetNativeClientBufferANDROID`, `eglCreateImageKHR`, `glEGLImageTargetTexture2DOES` `eglGetProcAddress` ile.
  - `prepare_reader`: `AImageReader_newWithUsage(w,h,AIMAGE_FORMAT_PRIVATE,AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,4,&r)` + `AImageReader_setImageListener` (listener yalnızca `Event` işaretler) + `AImageReader_getWindow`. Eski okuyucu ve önbellek (EGLImage+doku) yıkılır.
  - Önbellek: anahtar `AHardwareBuffer_getId`, en çok 16 giriş, giriş = `{id, EGLImageKHR, GLuint tex, bool nearest}`; doku girişte bir kez bağlanır, kare başına yalnızca `glBindTexture`. `eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, eglGetNativeClientBufferANDROID(hb), {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE})`.
  - Kare: `AImageReader_acquireLatestImage` → `AImage_getHardwareBuffer` + `AImage_getCropRect` + `AHardwareBuffer_describe` → `crop_to_uv` (uniform `vec4`) → viewport = `aspect_fit(crop_w, crop_h, EGL_WIDTH, EGL_HEIGHT)`, arka plan siyah; filtre `GL_NEAREST` yalnızca `is_one_to_one`, aksi `GL_LINEAR` (doku parametresi yalnızca değişince ayarlanır). Sonra imleç: ikinci program, 2D RGBA doku (şekil değişince `glTexSubImage2D`/yeniden boyut; ≤256×256 önceden ayrılmış tampon, mutex altında kopya), `GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA`.
  - `eglSwapBuffers` döner dönmez `t_swap = now_us()`; `seq = AImage_getTimestamp / 1000` ile `Stats::trace`'ten `decode_us`, `render_us`, `recv_swap_us`, örnek halkası ve `rendered++` (ts→seq eşlemesi cihazda doğrulanır; tutmazsa FIFO ile eşleme yedeği ve nota yazılır). `acquireLatestImage`'ın bıraktığı ara kareler `Stats::dropped`'a **eklenmez** (host kaybı değil), `decoded - rendered` farkı ayrı raporlanır.
  - Tutulan görüntü: son çizilen `AImage` imleç-yalnız yeniden çizim için tutulur; yenisi çizilince eskisi `AImage_deleteAsync(img, fence_fd)` ile bırakılır (`EGL_SYNC_NATIVE_FENCE_ANDROID` + `eglDupNativeFenceFDANDROID`, uzantı yoksa `glFinish` + `fd=-1`). `maxImages=4` tutulan 1 + en son 1 ile yeter.
  - İmleç-yalnız değişimde son dokuyla yeniden çizim (yeni decode beklenmez; swap sonrası arka tampon tanımsız olduğundan her zaman tam çizim). Henüz video karesi yoksa yalnızca siyah.
  - `set_surface(win)`: `eglCreateWindowSurface`, `makeCurrent`, **sonra** `ANativeWindow_setFrameRate(win, 60.0f, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)` (yalnızca ipucu); `null` → `makeCurrent(NO_SURFACE)`, `eglDestroySurface`, pencere `release`; çağrı dönmeden render iş parçacığı yüzeyi bırakmış olmalıdır (Surface ömrü).
- [ ] **Step 5:** `ctest` tamamı PASS; `./gradlew assembleDebug` yeşil.
- [ ] **Step 6: Commit** `feat(android): add GLES renderer (AImageReader, EGLImage cache, OES, cursor sprite)`

---

### Görev 8: `perf_hint` + `session` + `jni_bridge` + Kotlin kabuk

**Files:** Create `perf_hint.{hpp,cpp}`, `session.{hpp,cpp}`; Modify `jni_bridge.cpp`, `MainActivity.kt`, `DiagnosticsActivity.kt`; Create `NativeBridge.kt`

**Interfaces:**
- Produces:
  - `class PerfHint { static std::unique_ptr<PerfHint> create_for_current_thread(int64_t target_ns = 16'666'667); void report(int64_t actual_ns); }` — `APerformanceHint_getManager` / `createSession(manager, tids, 1, target_ns)` / `reportActualWorkDuration`; null yönetici/oturum → no-op (log). Decoder-worker ve render iş parçacıkları kendi örneğini oluşturur (Görev 6 ve 7 çağrı noktaları buradan bağlanır: worker turu süresi, çizim süresi).
  - `class Session : ConfigListener, DecoderEvents { bool start(std::string caps_json); void stop(); void set_surface(JNIEnv*, jobject surface /*null*/); void set_overlay(bool); std::string last_stats_line(); }`.
  - `NativeBridge` (Kotlin `object`, `System.loadLibrary("mayaclient")`): `external fun start(capsJson: String): Boolean`, `stop()`, `surfaceCreated(surface: Surface)`, `surfaceDestroyed()`, `setOverlay(enabled: Boolean)`, `lastStatsLine(): String`. (Instrumented test kancaları Görev 10'da eklenir.) JNI adları `Java_dev_mayamirror_client_NativeBridge_*`.

- [ ] **Step 1: Session davranışı (kod değil, sözleşme; Step 4'te cihazda doğrulanır):**
  - `start`: ikinci çağrı no-op; caps JSON parse hatası → false; havuz/kuyruk/renderer/decoder/net/control kurulur, `NetReader.start()`. Surface `start`'tan önce gelmiş olabilir: `set_surface` pencereyi saklar, `start` uygular.
  - `on_config` (kontrol iş parçacığı): `config_requires_rebuild(eski,yeni)` false ise yalnızca `logical_*`/`session_id` güncellenir. True ise: `decoder.stop()` → `renderer.prepare_reader(enc_w, enc_h)` → `decoder.start(params, window)` (yalnızca surface varsa) → `request_idr(MAYA_IDR_REASON_CONFIG_CHANGE)`. Surface yoksa pencere kurulumu `set_surface` anına ertelenir.
  - `set_surface(win)`: win → `renderer.set_surface(win)`, son CONFIG varsa `decoder.start` + `request_idr(MAYA_IDR_REASON_START)`. `null` → `decoder.stop()` (kuyruk boşaltılır) sonra `renderer.set_surface(nullptr)` (senkron). `stop()`: `BYE(NORMAL)` gönder, net durdur, decoder, renderer, hepsi join; idempotent. `on_connected` sonrası yeni CONFIG gelene dek decoder çalışmaz; bağlantı kopunca (`on_disconnected`) decoder ve kuyruk sıfırlanır, tekrar bağlanınca HELLO→CONFIG→IDR akışı baştan işler.
  - Her saniye STATS satırı `__android_log_print(INFO, "MAYACLIENT", ...)` ve `last_stats_line()` için saklanır.
- [ ] **Step 2: Kotlin.** `MainActivity`: `SurfaceView` tam ekran; `WindowInsetsControllerCompat(window, view)` ile bars gizli + `BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE`; `FLAG_KEEP_SCREEN_ON`; `layoutInDisplayCutoutMode = LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES`; `onCreate`: `CapsCollector.collect` → `DisplayModeSelector.select` → `window.attributes.preferredDisplayModeId = mode.id` (seçim null ise dokunma), `HelloJson.build`. `SurfaceHolder.Callback`: `surfaceCreated` → `NativeBridge.surfaceCreated(holder.surface)`, `surfaceDestroyed` → `NativeBridge.surfaceDestroyed()`. `onStart` → `NativeBridge.start(capsJson)`, `onStop` → `NativeBridge.stop()`. `onStart`'tan 1.5 s sonra `Log.i("MAYACLIENT", "display mode id=… WxH@Hz")` (`display.mode`). Dokunma dinleyicisi YOK (dokunma PC'ye gitmez; zoom S12). `DiagnosticsActivity`: ScrollView+TextView, 1 s'de bir yenilenir: cihaz/SoC, tüm Display modları + mevcut mod, seçilen çözücü ve yedek, her HW çözücü için (S03 `Caps.kt`'den) `FEATURE_LowLatency`/boyut/performans noktası/`supportedVendorParameters`, `NativeBridge.lastStatsLine()`; caps JSON `Log.i`'a da yazılır.
- [ ] **Step 3:** `./gradlew assembleDebug assembleRelease testDebugUnitTest` → yeşil (R8 JNI adlarını `-keepclasseswithmembernames` ile korur; release imzasızdır, yalnızca derleme denetimi).
- [ ] **Step 4: [TABLET]** `adb install -r app/build/outputs/apk/debug/app-debug.apk`; `adb shell am start -n dev.mayamirror.client/.MainActivity` — host yokken: uygulama çökmez, tam ekran siyah, `adb logcat -s MAYACLIENT` ~200 ms aralıkla yeniden bağlanma denemesi gösterir, ana ekrana çıkıp dönüşte `stop`/`start` log'lanır, çökme/ANR yok. `DiagnosticsActivity` açılıp mod ve çözücü adını gösterir.
- [ ] **Step 5: Commit** `feat(android): add session wiring, JNI bridge, perf hints and Kotlin shell`

---

### Görev 9: `maya-testsend --corrupt-every N` (host, TDD)

**Files:** Create `host/tools/common/corrupt.{hpp,cpp}`, `host/tests/unit/test_corrupt.cpp`; Modify `host/tools/CMakeLists.txt` (`maya_tools_common`'a `common/corrupt.cpp`), `host/tools/testsend/main.cpp`, `host/tests/integration/roundtrip.sh`

**Interfaces:**
- Produces: `namespace maya::tools { enum class CorruptKind { Slice, Truncate }; bool corrupt_au(std::vector<uint8_t>& au, CorruptKind kind); }` — `Slice`: ilk VCL NAL'in (tip ≤ 31) 2 baytlık NAL başlığından sonraki 12 bayt `0xFF` (kısa ise kalanı); başlangıç kodu/NAL başlığı ve boyut korunur. `Truncate`: AU, ilk VCL NAL başlığından sonra 8 payload baytı kalacak biçimde kesilir. VCL NAL yoksa `false`, AU değişmez.
- `testsend` seçenekleri: `--corrupt-every N` (N ≥ 1, varsayılan kapalı; geçersiz → usage hatası, çıkış 2), `--corrupt-kind slice|truncate` (varsayılan `slice`), `--color-range 0|1` (varsayılan 1, CONFIG `color_range`; G8 yeniden doğrulaması için). Gönderilen sıra sayısı `sent % N == N-1` olan **IRAP olmayan** AU'lar bozulur (IDR/param set asla bozulmaz; geçici `std::vector` kopyası gönderilir, kaynak veri değişmez). Özet satırına `corrupted=<n>` eklenir.

- [ ] **Step 1: Failing testler** (`test_corrupt.cpp`, `short_1472x920.hevc`'nin ilk P-AU'su ve bir IDR-AU'su `split_aus_hevc` ile alınır):
  - `Corrupt.SliceKeepsStartCodeHeaderAndSize`: boyut aynı; ilk 3+2 bayt aynı; sonraki 12 bayt `0xFF`; diğer baytlar aynı.
  - `Corrupt.TruncateShrinksToHeaderPlus8`.
  - `Corrupt.ReturnsFalseWithoutVcl`: yalnızca VPS/SPS/PPS içeren buffer → false, değişmez.
  - `Corrupt.ShortVclPayloadClamped`.
- [ ] **Step 2:** `cmake --build host/build... && ctest` (S05 preset'i) `-R Corrupt` → FAIL.
- [ ] **Step 3:** `corrupt.cpp` (`split_nals_hevc` yeniden kullanılır) + `testsend` bayrakları ve gönderim döngüsü değişikliği.
- [ ] **Step 4: Entegrasyon.** `roundtrip.sh`'e tur ekle: `--fps 240 --frames 60 --corrupt-every 20` → send stdout `corrupted=3`, recv çıkış 0 (testrecv içerik doğrulamaz), çıktı dosyası `cmp` ile girdiden **farklı**, boyut aynı; ayrıca `--corrupt-every abc` çıkış kodu 2.
- [ ] **Step 5:** `ctest --test-dir host/build...` tümü PASS (mevcut `roundtrip` dahil).
- [ ] **Step 6: Commit** `feat(tools): add --corrupt-every, --corrupt-kind and --color-range to maya-testsend`

---

### Görev 10: Instrumented çözme testi

**Files:** Create `android/app/src/androidTest/assets/test_1472x920.hevc` (kopya `host/tests/data/short_1472x920.hevc`), `…/androidTest/kotlin/dev/mayamirror/client/{AnnexBSplitter,DecodeInstrumentedTest}.kt`; Modify `jni_bridge.cpp`, `NativeBridge.kt`, `decoder.cpp` (yalnızca sayaç erişimi)

**Interfaces:**
- Produces (test kancaları, ürün yolunu kullanır, ağ ve EGL yok): `NativeBridge.selfTestBegin(w: Int, h: Int): Boolean` (ofscreen `AImageReader` + `Decoder`; okuyucu listener'ı `acquireLatestImage`+`AImage_delete` ile boşaltır), `selfTestPush(buf: ByteArray, off: Int, len: Int, keyframe: Boolean, seq: Int): Boolean` (havuz slotuna kopya + kuyruğa; dolu ise bloklar, 5 s zaman aşımı), `selfTestResult(): IntArray` = `[decoded, errors, recoveries, dropped]`, `selfTestEnd()`. `AnnexBSplitter.split(bytes): List<IntRange>` S03 `Parser.kt` `annexB(hevc=true)` mantığıdır (VCL + `first_slice_segment_in_pic_flag`; 36/37/38/40 mevcut AU'ya ait).

- [ ] **Step 1: Failing test:** `DecodeInstrumentedTest.decodesAllAusWithoutError`: asset okunur, bölünür (`assertEquals(180, aus.size)` — roundtrip testi 180 kare bekliyor), hepsi 60 fps'ten bağımsız (sırasıyla, bloklayan push) gönderilir, 10 s içinde `decoded == 180`, `errors == 0`, `dropped == 0`. İkinci test `recoversAfterGarbageAu`: 30. AU'dan sonra tek AU 0xFF'lerle bozulur → `recoveries ≥ 1` **veya** (çözücü gizlerse) `errors == 0 && decoded ≥ 179`; ardından dosya başından IDR ile devam edilince çıkış sürer (bu testin hangi dala girdiği Görev 11 notuna yazılır).
- [ ] **Step 2: [TABLET]** `cd android && ./gradlew connectedDebugAndroidTest` → derlenmez/FAIL (kancalar yok).
- [ ] **Step 3:** JNI kancaları + `AnnexBSplitter` yaz.
- [ ] **Step 4: [TABLET]** `./gradlew assembleDebug testDebugUnitTest connectedDebugAndroidTest` → `BUILD SUCCESSFUL`, 2 instrumented test geçer.
- [ ] **Step 5:** `git check-ignore android/app/src/androidTest/assets/test_1472x920.hevc` boş çıktı (ignore edilmiyor) ve `git status` dosyayı gösterir.
- [ ] **Step 6: Commit** `test(android): add instrumented decode test with 1472x920 clip`

---

### Görev 11: Cihazda doğrulama ve kapanış

Tümü **[TABLET]**; host'ta `maya-testsend` derlidir (`host/build…/tools/`). Her koşuda: `adb reverse tcp:27183 tcp:27183; adb reverse tcp:27184 tcp:27184`, `adb logcat -c`, uygulama açık ve ekran uyanık. Ham çıktılar `docs/olcumler/S09-android-istemci.md` içine tarih, komut ve sayılarla yazılır.

**Files:** Create `docs/olcumler/S09-android-istemci.md`; Modify `docs/olcumler/G8-renk-araligi.md` (S09 yeniden doğrulama bölümü), `sessions/ilerleme.md` (S09 ✅ + kayıt; Kalıcı Bilgiler "Renk aralığı"), `karar.md` (yalnızca G8 sonucuna göre K-07 notu ve §13 satırı)

- [ ] **Step 1: E2E 60 fps.** `maya-testsend --file docs/olcumler/test-akislari/desktop_2944x1840.hevc --loop --fps 60` (ad `WxH` içerir). Uygulamayı başlat. Beklenen: tablette görüntü; `logcat -s MAYACLIENT` 10 ardışık STATS satırında `rend` 58–62; `adb shell dumpsys SurfaceFlinger | grep -i 'refresh-rate\|activeMode'` panel 120 Hz; log'daki `display mode … @120`. **[KULLANICI]** görüntünün düzgün/kayıpsız olduğunu teyit eder.
- [ ] **Step 2: Gecikme.** 60 s koşuda `render_us p95 ≤ 10000` (çıkış ölçütü), `decode_us p50/p95` (G6: ≈10/13 ms) ve `recv_swap_us p95` kaydedilir. ≤10 ms tutmazsa nedenle (GPU/swap bloklaması, `PerfHint` etkisi) rapora yazılır; karar değişikliği yapılmaz, kullanıcıya bildirilir.
- [ ] **Step 3: Panel modu.** `preferredDisplayModeId` kapalı karşılaştırma isteğe bağlı; zorunlu olan: SurfaceFlinger'da 120 Hz'in uygulama içindeyken gerçekten aktif olması ve `setFrameRate(60)` ile 60'a düşmemesi (G9).
- [ ] **Step 4: G8 renk yeniden doğrulaması (zorunlu).** Her iki akış için (`--size 2944x1840` verilmeli, ad `WxH` taşımıyor; hem varsayılan `--color-range 1` hem `--color-range 0` CONFIG ipucuyla): `maya-testsend --file …/color_bars_{limited,full}_tag.hevc --size 2944x1840 --loop --fps 60`; bir saniye bekle; `adb exec-out screencap -p > $TMPDIR/cb.png`; `python3 -I spikes/S03-probe-app/analyze_png.py color $TMPDIR/cb.png`. Beklenen (G8 tablosu): limited etiketli → Y=16→0, Y=235→255; full etiketli → dört çubuk ayrı (0/≈20, 235, 0, 255). **Başarısızsa:** (a) önce `color-range` ipucunu ve AImageReader/dataspace yolunu inceleyip bir kez düzeltmeyi dene; (b) yine yanlışsa K-07'yi limited'e çeviren bir `karar.md` değişikliğidir: DURDUR, `karar.md` K-07 + §13 güncelle, host S07 etkisini (VUI `video_full_range_flag=0`, VPP `VA_SOURCE_RANGE`, `MayaConfig.color_range` varsayılanı) ilerleme.md'ye ve kullanıcıya bildir. Başarılıysa K-07'ye "[DOĞRULANDI, GLES yolu, S09]" ekle.
- [ ] **Step 5: Kırpma ve ölçek (G10, GLES yolunda).** `crop_{2944x1840,2208x1380,1960x1224,1472x920}.hevc` sırayla (bunlar aynı zamanda CONFIG değişimi/yeniden bağlanma testidir: testsend'i durdur-başlat, uygulama kendiliğinden yeni boyuta geçer, logcat'te `REQUEST_IDR reason=3` ve yeni görüntü). Her biri için `analyze_png.py crop`; beklenen G10 tablosu (halka kenarda, çöp satır yok). Sapma `crop_to_uv` yarım-texel kuralına geri döner.
- [ ] **Step 6: Bozuk AU kurtarma.** `maya-testsend … --loop --fps 60 --corrupt-every 120` (ve gerekirse `--corrupt-kind truncate`). Beklenen: testsend log'unda `REQUEST_IDR reason=1`, özet `idr_requests ≥ 1`; tablette görüntü bozulur ve ≤ ~1 s içinde toparlanır (**[KULLANICI]** gözle teyit; logcat `recoveries` artışı). MTK bozuk slice'ı sessizce gizlerse ve hiçbir hata gelmezse bunu rapora yaz: kurtarma yolu `--corrupt-kind truncate` ve instrumented test ile doğrulanmış sayılır, açık sorun olarak ilerleme.md'ye işlenir.
- [ ] **Step 7: Arka plan/ön plan.** Akış sürerken HOME'a bas, 5 s bekle, uygulamaya dön (`adb shell input keyevent KEYCODE_HOME`; `am start -n dev.mayamirror.client/.MainActivity`). Beklenen: ≤ ~2 s içinde görüntü kendiliğinden döner (logcat: `surfaceDestroyed`→`stop`→`start`→`REQUEST_IDR reason=2`); 5 ardışık döngüde çökme/sızıntı yok (`adb shell dumpsys meminfo dev.mayamirror.client` Native Heap kararlı). Testsend kapatılıp açılınca (host yeniden başlar) akış aynı biçimde döner.
- [ ] **Step 8: Nihai doğrulama.** `cd android && ./gradlew assembleDebug testDebugUnitTest connectedDebugAndroidTest` → yeşil; `ctest --test-dir android/native-tests/build` ve `host` ctest → yeşil.
- [ ] **Step 9: Belgeler.** `docs/olcumler/S09-android-istemci.md` (ölçümler, panel modu, kullanılan vendor anahtarları, `ts→seq` eşleme sonucu), G8 belgesine bölüm, `ilerleme.md` S09 kaydı + Kalıcı Bilgiler satırı, gerekiyorsa `karar.md`. Paralel S06/S08 ile `ilerleme.md`/`karar.md` birleştirme çakışması olabilir: yalnızca kendi satırlarını ekle.
- [ ] **Step 10: Commit** `docs(s09): record Android client measurements and close session`

---

## Self-Review

**Spec kapsamı:** [2] Gradle/manifest → G1; [3] Kotlin (MainActivity, DisplayModeSelector, DecoderSelector, CapsCollector, DiagnosticsActivity, NativeBridge) → G2, G3, G8; [4] net_reader → G4, control_client → G5, decoder → G6, renderer → G7, perf_hint + jni_bridge → G8; [5] JVM testleri → G2/G3, `native-tests/` iskeleti ve saf yardımcılar → G1/G4–G7, instrumented → G10, elle E2E → G11; `--corrupt-every` → G9. Çıkış ölçütleri: assembleDebug/test/connected → G10/G11 Step 8; 60 fps + `render_us` p95 → G11 Step 1–3; bozuk AU → G11 Step 6; arka plan → G11 Step 7; kapanış → G11 Step 9. İşlenmeyen yok.

**Tutarlılık:** `AuSlot/AuQueue/Event/ControlTx/NetCallbacks/Stats/ConfigListener/CursorSink/DecoderEvents/RecoveryPolicy/Rect/Uv` adları Ara Yüz Sözleşmesi ve görevlerde aynı. `request_idr(uint32_t)` ControlClient'ta tanımlı, `Session` (DecoderEvents) çağırır. `HelloCaps` JSON anahtarları Kotlin `HelloJson` ve C++ parser için tek şemadan.

**Orantı:** Ayrıntı yalnızca spec'in sabitlediği değerlerde ve kararsız algoritmalarda (yeniden bağlanma, async decoder, kırpma UV, geri basınç).
