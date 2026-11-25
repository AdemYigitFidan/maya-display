# S06 — Sanal Çıkış + KMS Plane Yakalama + Kare Saati: Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans. Steps use checkbox (`- [ ]`) syntax. Subagents: `model: sonnet`, `effort: medium`. Bu plan S07 ve S08'in KONTRATIDIR: isimler ve imzalar değiştirilmez.

**Hedef:** `maya-hostd`'nin "göz" kısmını yazmak: sanal çıkışı açıp kapatan `VirtualOutput`, ekran değişince kopyasız dmabuf veren `KmsPlaneCapture`, boşta hiç uyanmayan ve aktifken vblank'e kilitli çalışan `FramePacer` + `FrameLoop`.

**Mimari:** Sistem arayüzleri (RandR, DRM kaynak sorgusu) arayüz arkasındadır, durum mantığı sahte nesnelerle birim test edilir. `FramePacer` saf durum makinesidir (olay girer, `PacerAction` çıkar). `FrameLoop` tek bir epoll iş parçacığında XDamage + DRM vblank + eventfd'yi birleştirir. Gerçek davranış `hw` etiketli testlerle doğrulanır.

**Teknoloji:** C++20, CMake 3.28/Ninja, GoogleTest, libdrm 2.4.125 (`drmWaitVBlank` + `DRM_VBLANK_EVENT`, `drmModeGetFB2`, `drmCloseBufferHandle`), xcb 1.15 (xcb-randr, xcb-damage).

**Spec:** `sessions/S06-host-sanal-cikis-yakalama-kare-saati.txt` (YAPILACAKLAR [2]–[7], YAPILMAYACAKLAR, KURALLAR, ÇIKIŞ ÖLÇÜTLERİ bağlayıcı). Bağlam: `karar.md` K-01, K-04, K-05, K-06, K-14, K-21, §6 G1/G3/G13; `sessions/planlama.md` §3, §4 S06; `docs/olcumler/G1-*, G3-*, G13-*`.

## Global Kısıtlar
- Konnektör **DP-5** (xrandr: `DisplayPort-4`). AMD kartı sysfs `vendor == 0x1002` ile dinamik bulunur. `card2` kodda, testte veya betikte **sabit yazılmaz**.
- Aç: sysfs `status`'a `on`. Kapat: önce RandR `--off` eşdeğeri, sonra sysfs `off`. **`detect` kullanılmaz** (G1: emüle sink bağlı kalır).
- DRM istemci yetenekleri: `DRM_CLIENT_CAP_UNIVERSAL_PLANES=1` **ve** `DRM_CLIENT_CAP_ATOMIC=1` (plane `SRC_*`/`CRTC_*` yalnızca okunur).
- TearFree **on** zorunlu: FB = mod boyutu, XR24, modifier `0x0200000010401b04`, tek düzlem, 2 buffer döner. Çok düzlemli/DCC FB (TearFree off/auto) desteklenmez ve hata verir.
- `drmWaitVBlank` çıkış açıldıktan/mod değiştikten sonra birkaç yüz ms `EBUSY` döner: **50 ms aralıkla en fazla 2 s** yeniden denenir. vblank periyodu ≈16.712 ms.
- `drmModeGetFB2` / `drmPrimeHandleToFD` `CAP_SYS_ADMIN` ister (`setcap cap_sys_admin,cap_sys_nice+ep`; derleme yeniden yapılınca yetki düşer).
- Mutter X11 her karede tam ekran hasar üretir: "boşta" kararı **XDamage olayının hiç gelmemesine** göre verilir. Aktifken FB_ID değişen her vblank'te kare üretilir (içerik aynı olsa da). Kodlanmış kare atılmaz, geri basınç kodlamadan önce uygulanır (K-14).
- GEM handle'ları `drmCloseBufferHandle` ile hemen kapatılır, dmabuf fd'si `FbCache`'te tutulur. Her `drmModeFree*` çağrısı RAII ile.
- Yasak: CPU piksel okuma (mmap/memcpy), debugfs, VA/encode/ağ/imleç, FFmpeg/GStreamer. Sistem değişiklikleri (udev, setcap, grup üyeliği) yalnızca kullanıcı onayıyla ve geri alma komutuyla.
- Derleme bayrakları `-Wall -Wextra -Werror -Wconversion -Wsign-conversion` (`maya_warnings`). Debug preset ASan+UBSan. Hata yönetimi `Result`/`Err` (istisna yok). Zaman: `now_us()` (`CLOCK_MONOTONIC`).
- **Testler daima `timeout` altında çalışır.** `hw` etiketli testler varsayılan test presetlerinden dışlanır; çalıştırmak için bu planın eklediği `debug-hw` presetini kullan. hw testleri bitince sanal çıkış **KAPALI** bırakılır.
- Kod/commit İngilizce. Commit sonuna: `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## İnceleme Odağı
1. **Eski `fb_id` yeniden kullanımı** (TearFree aç/kapa veya mod değişiminden sonra çekirdek aynı id'yi başka buffer'a verebilir). Beklenen: önbellek RandR olayında/`invalidate()`'te temizlenir, boyut her zaman moda eşit. Test: `HwCapture.TearFreeToggleInvalidatesCache`, `FbCache.ReinsertSameIdReplaces`.
2. **TearFree kapalıyken çok düzlemli FB.** Beklenen: yanlış dmabuf vermek yerine `ENOTSUP` + açıklayıcı mesaj, handle/fd sızıntısı yok. Test: `HwCapture.RejectsMultiPlaneFbWhenTearFreeOff`.
3. **Çıkış kapatılırken yakalama sürüyor** (plane `fb_id=0`, `GetFB2` `ENOENT`). Beklenen: çökmeden `Err`, döngü yaşar, sızıntı yok. Test: `HwVirtualOutput.CaptureAfterDisableFailsCleanly`.
4. **Gönderici hiç boşalmıyor** (`busy` sonsuz). Beklenen: kare kodlanmaz, kirli bayrağı kalır, iyileştirme ertelenir, bellek büyümez. Test: `FramePacer.BusyDefersRefinement`, `FramePacer.BusyForeverNoCapture`.
5. **`status` yazılamıyor** (kullanıcı `video` grubunda değil). Beklenen: `EACCES` + udev kuralı/grup ipucu içeren mesaj. **vblank EBUSY 2 s'den uzun sürüyor / X bağlantısı kopuyor.** Beklenen: döngü sonsuz dönmeden `Err` ile çıkar. Test: `VirtualOutput.EnableFailsWithHintWhenStatusNotWritable`, `VblankRetry.GivesUpAfterTwoSeconds`.

---

## Dosya Yapısı
```
host/CMakeLists.txt                        (değişir: libdrm→maya_core, yeni maya_hw, tests/hw)
host/CMakePresets.json                     (değişir: debug-hw, relwithdebinfo-hw test presetleri)
host/src/common/drm_device.hpp/.cpp        kart seçimi, KmsPath çözümü, IKmsResources
host/src/output/randr.hpp                  Mode, OutputInfo, IRandr (saf arayüz)
host/src/output/randr_xcb.hpp/.cpp         IRandr'ın xcb-randr gerçeklemesi
host/src/output/virtual_output.hpp/.cpp    enable/disable/modlar/TearFree/RandR olayları
host/src/capture/fb_cache.hpp/.cpp         LRU fb_id → dmabuf fd
host/src/capture/kms_plane_capture.hpp/.cpp
host/src/clock/frame_pacer.hpp/.cpp        saf durum makinesi
host/src/clock/vblank_util.hpp/.cpp        vblank bayrakları + yeniden deneme politikası (saf)
host/src/clock/frame_loop.hpp/.cpp         epoll döngüsü, iş parçacığı, sayaçlar
host/tests/unit/test_{drm_device,kms_resolve,fb_cache,virtual_output,frame_pacer,vblank_util}.cpp
host/tests/hw/CMakeLists.txt, hw_common.hpp, capture_smoke.cpp, test_hw.cpp
host/scripts/dev-setcap.sh, host/scripts/gen_activity.sh
host/packaging/udev/70-maya-mirror.rules   (taslak)
docs/olcumler/S06-capture-smoke.md         (ölçüm kaydı), sessions/ilerleme.md (kapanış)
```

## Ara Yüz Sözleşmesi (birebir; `namespace maya`)

```cpp
// common/drm_device.hpp
struct KmsPath { uint32_t connector_id, crtc_id, crtc_index, primary_plane_id; };
struct KmsConnector { uint32_t id; std::string name; uint32_t encoder_id; };  // name "DP-5"
struct KmsPlane { uint32_t id; bool primary; uint32_t crtc_id; uint32_t possible_crtcs; };
struct IKmsResources { virtual ~IKmsResources() = default;
  virtual std::vector<KmsConnector> connectors() const = 0;
  virtual uint32_t encoder_crtc(uint32_t encoder_id) const = 0;   // 0 = none
  virtual std::vector<uint32_t> crtcs() const = 0;                // index = crtc_index
  virtual std::vector<KmsPlane> planes() const = 0; };
Result<KmsPath> resolve_kms_path(const IKmsResources&, std::string_view connector_name);
Result<std::string> select_amd_card(const std::string& drm_class_dir, std::string_view connector); // "card2"
Result<std::string> find_render_node_name(const std::string& drm_class_dir, std::string_view card); // "renderD128"
class DrmDevice {  // move-only
  static Result<DrmDevice> open_amd_with_connector(std::string_view connector_name);
  int fd() const; std::string sysfs_card_path() const;   // "/sys/class/drm/cardX"
  std::string render_node_path() const;                  // "/dev/dri/renderDN"
  std::string connector_name() const;
  Result<KmsPath> resolve(std::string_view connector_name) const; };

// output/randr.hpp
struct Mode { uint32_t id; uint16_t width, height; double refresh_hz; bool preferred; };
struct OutputInfo { std::string name; bool connected; bool crtc_active; int32_t x, y;
                    std::optional<Mode> current_mode; std::vector<Mode> modes; };
struct IRandr { virtual ~IRandr() = default;
  virtual Result<std::vector<OutputInfo>> list_outputs() = 0;            // yeniden probe eder
  virtual Result<void> enable_output(std::string_view name, uint32_t mode_id, int32_t x, int32_t y) = 0;
  virtual Result<void> disable_output(std::string_view name) = 0;        // RandR --off eşdeğeri
  virtual Result<void> set_enum_property(std::string_view name, std::string_view prop, std::string_view value) = 0;
  virtual std::optional<std::string> output_changed(const xcb_generic_event_t&) = 0; };
std::unique_ptr<IRandr> make_xcb_randr(xcb_connection_t*);

// output/virtual_output.hpp
std::string randr_name_for(std::string_view drm_name);   // "DP-5" -> "DisplayPort-4"; çevrilemezse ""
struct VirtualOutputDeps { std::string connector, status_path; std::unique_ptr<IRandr> randr;
  std::chrono::milliseconds poll_interval{100}, connect_timeout{3000}, mutter_grace{1500}; };
class VirtualOutput {  // move-only
  static Result<VirtualOutput> create(const Config&, DrmDevice&, xcb_connection_t*);
  static Result<VirtualOutput> create(VirtualOutputDeps);                // test girişi
  Result<void> enable(); Result<void> disable(); bool connected() const;
  Result<std::vector<Mode>> modes(); Result<Mode> current_mode();
  Result<void> set_tearfree(bool on); std::string randr_name() const;
  void on_randr_event(const xcb_generic_event_t&);                       // mod değişince cb
  void set_mode_change_callback(std::function<void(const Mode&)>); };

// capture/fb_cache.hpp
struct FbMeta { uint32_t width = 0, height = 0, fourcc = 0, num_planes = 1; uint64_t modifier = 0;
                uint32_t pitch[4]{}, offset[4]{}; };
class FbCache {
  struct Entry { int fd; FbMeta meta; };
  FbCache(size_t capacity = 4, std::function<void(int)> closer = default_close);
  void set_on_evict(std::function<void(uint32_t fb_id)>);
  const Entry* find(uint32_t fb_id);                   // LRU'yu günceller
  void insert(uint32_t fb_id, int fd, FbMeta meta = {});  // fd sahipliği devralınır
  void clear();   // her giriş için closer + on_evict;  ~FbCache yalnızca closer çağırır
  size_t size() const; };

// capture/kms_plane_capture.hpp
struct Rect { uint32_t x, y, w, h; };
struct CapturedFrame { uint32_t fb_id; int dmabuf_fd; uint32_t width, height, fourcc; uint64_t modifier;
  uint32_t num_planes; uint32_t pitch[4], offset[4]; Rect src; uint64_t t_vblank_us; };
class KmsPlaneCapture {  // move-only; DrmDevice'tan uzun yaşamamalı
  static Result<KmsPlaneCapture> create(DrmDevice&, const KmsPath&);
  Result<std::optional<CapturedFrame>> poll(uint64_t t_vblank_us);   // fb değişmediyse nullopt
  Result<uint32_t> peek_fb_id();                                      // yalnızca GetPlane
  Result<CapturedFrame> capture_current(uint64_t t_vblank_us);        // fb değişmese de kare verir
  void invalidate();                  // önbellek + son fb_id sıfırlanır
  FbCache& cache(); uint32_t last_gem_handle() const; };              // son: yalnızca sızıntı testi

// clock/frame_pacer.hpp
enum class PacerState { Idle, Active };  enum class FrameKind { Normal, Refinement };
struct PacerAction { bool arm_vblank = false, disarm_vblank = false;
                     std::optional<FrameKind> capture; bool force_idr = false; };
class FramePacer {
  explicit FramePacer(uint64_t refine_after_us = 150000);
  PacerAction on_damage(uint64_t t_us);  PacerAction on_vblank(uint64_t t_us, bool fb_changed);
  PacerAction on_sender_busy(bool busy); PacerAction on_idr_requested();
  PacerState state() const; };

// clock/vblank_util.hpp
unsigned vblank_type_flags(uint32_t crtc_index);   // 0→0, 1→DRM_VBLANK_SECONDARY, n→(n<<HIGH_SHIFT)&HIGH_MASK
std::optional<uint64_t> vblank_retry_delay_us(int err, uint64_t elapsed_us); // EBUSY && elapsed<=2e6 → 50000

// clock/frame_loop.hpp
struct LoopStats { uint64_t wakeups_total, wakeups_idle, vblanks, fb_changes, fb_unique,
                   frames_captured, damage_events, capture_errors; };
struct FrameLoopCallbacks {
  std::function<void(const CapturedFrame&, FrameKind, bool force_idr)> on_frame;  // yalnızca çağrı süresince geçerli
  std::function<void(PacerState)> on_state_change;
  std::function<void(const xcb_generic_event_t&)> on_randr_event; };
struct FrameLoopOptions { uint64_t refine_after_us = 150000; Rect output_rect{}; bool realtime = true; };
class FrameLoop {
  static Result<std::unique_ptr<FrameLoop>> create(DrmDevice&, KmsPlaneCapture&, xcb_connection_t* events_conn,
                                                    const KmsPath&, FrameLoopOptions, FrameLoopCallbacks);
  Result<void> start();  Result<void> stop();   // stop: iş parçacığını birleştirir, döngü çıkış durumunu döner
  void set_sender_busy(bool); void request_idr();  // her iş parçacığından güvenli (eventfd)
  LoopStats stats() const; PacerState state() const; };
```

---

### Task 1: Bağımlılık bağlantısı + `DrmDevice` (kart seçimi, KmsPath çözümü)

**Files:**
- Modify: `host/CMakeLists.txt` (`maya_core` → `PkgConfig::MAYA_libdrm` PUBLIC)
- Create: `host/src/common/drm_device.hpp`, `host/src/common/drm_device.cpp`
- Test: `host/tests/unit/test_drm_device.cpp`, `host/tests/unit/test_kms_resolve.cpp`

**Interfaces:**
- Consumes: `Result`, `UniqueFd`, `Err`.
- Produces: `KmsPath`, `IKmsResources`, `resolve_kms_path`, `select_amd_card`, `find_render_node_name`, `DrmDevice` (bkz. sözleşme). Başlık libdrm başlığı içermez.

Eksik sistem paketi yok (libdrm, xcb, xcb-randr, xcb-damage dev paketleri S05'te bulundu). Gerçek libdrm sorguları `drm_device.cpp` içinde özel `DrmKmsResources : IKmsResources` ile yapılır.

- [ ] **Step 1: `test_drm_device.cpp` — geçici dizinde sahte sysfs ağacı (`std::filesystem::temp_directory_path()/…`, fixture TearDown'da silinir) ile başarısız testleri yaz**
  - `DrmDevice.SelectsAmdCardWithConnector`: `card0`(vendor `0x10de\n`, `card0-DP-5` var) + `card2`(`0x1002\n`, `card2-DP-5`) + `version` dosyası → `select_amd_card(root,"DP-5").value()=="card2"`. İkinci varyant: kartı `card7` yap, sonuç `"card7"` (sabit numara yok).
  - `DrmDevice.SkipsAmdCardWithoutConnector`: iki AMD kartı, yalnızca `card3` altında `card3-DP-5` → `"card3"`.
  - `DrmDevice.IgnoresConnectorEntriesAsCards`: yalnızca `card2-DP-5` dizini var (`card2` yok) → `error().code==ENODEV`.
  - `DrmDevice.NoAmdCardWithConnector`: yalnızca NVIDIA kartı → `ENODEV`, mesaj `"DP-9"` konnektör adını içerir.
  - `DrmDevice.RenderNodeFound`: `card2/device/drm/{card2,renderD128}` → `"renderD128"`; `RenderNodeMissing` → `ENOENT`.
- [ ] **Step 2: `test_kms_resolve.cpp` — `FakeKms : IKmsResources` ile yaz**
  - `KmsResolve.ResolvesEnabledConnector`: connectors `{{10,"eDP-1",20},{11,"DP-5",21}}`, `encoder_crtc(21)=368`, crtcs `{367,368}`, planes `{149 primary crtc_id=368}` → `KmsPath{11,368,1,149}`.
  - `KmsResolve.ConnectorNotFound` → `ENOENT`. `KmsResolve.NotEnabled` (encoder_id=0 veya `encoder_crtc==0`) → `ENODEV`, mesaj "enable" kelimesini içerir.
  - `KmsResolve.PrefersPlaneBoundToCrtc`: iki primary plane, biri `crtc_id==368` → o seçilir. `KmsResolve.FallsBackToPossibleCrtcs`: hiçbiri bağlı değil, `possible_crtcs` bit 1 set olan seçilir. `KmsResolve.IgnoresNonPrimaryPlanes` ve `KmsResolve.NoPrimaryPlane` (`ENOENT`).
- [ ] **Step 3: Çalıştır, derleme hatasıyla başarısız olduğunu gör**
  Run: `cd host && cmake --preset debug && timeout 300 cmake --build --preset debug 2>&1 | tail -5`  — Expected: `drm_device.hpp` yok hatası.
- [ ] **Step 4: Gerçekle**
  - `select_amd_card`: `drm_class_dir` içinde adı `card[0-9]+` olan (içinde `-` olmayan) girdileri sıralı gez; `<card>/device/vendor` `strtoul(…,16)==0x1002` ve `<root>/<card>-<connector>` var olmalı.
  - `find_render_node_name`: `<card>/device/drm/` altındaki `renderD*`.
  - `DrmDevice::open_amd_with_connector`: `/sys/class/drm` ile seç, `/dev/dri/<card>` `O_RDWR|O_CLOEXEC`, `drmSetClientCap` ile UNIVERSAL_PLANES ve ATOMIC (ikisi de zorunlu, hata → `Err`).
  - `resolve_kms_path`: algoritma `spikes/S02-common/kms_util.h::kms_find` ile aynı (referans; kopyalanmaz). Konnektör adı gerçekte `drmModeGetConnectorTypeName(type) + "-" + type_id`.
- [ ] **Step 5: Birim testler geçsin**
  Run: `cd host && timeout 300 ctest --preset debug -R 'DrmDevice|KmsResolve' --output-on-failure` — Expected: tümü PASS (ASan/UBSan temiz).
- [ ] **Step 6: Commit**
  ```bash
  git add host/CMakeLists.txt host/src/common/drm_device.* host/tests/unit/test_drm_device.cpp host/tests/unit/test_kms_resolve.cpp
  git commit -m "feat(host): add DrmDevice with dynamic AMD card selection and KMS path resolution"
  ```

---

### Task 2: `FbCache` + `maya_hw` kütüphane bağlantısı

**Files:**
- Modify: `host/CMakeLists.txt` (yeni `maya_hw` STATIC: glob `src/output|capture|clock/*.cpp`, `PUBLIC` include dizinleri bu üç klasör, `PUBLIC maya_core PkgConfig::MAYA_xcb PkgConfig::MAYA_xcb_randr PkgConfig::MAYA_xcb_damage`, `PRIVATE maya_warnings`; `maya_tests`'e `maya_hw` ekle)
- Create: `host/src/capture/fb_cache.hpp`, `host/src/capture/fb_cache.cpp`
- Test: `host/tests/unit/test_fb_cache.cpp`

**Interfaces:**
- Produces: `FbMeta`, `FbCache` (sözleşme). `closer` varsayılanı `::close`; testte sayaç tutan sahte kapatıcı verilir.

- [ ] **Step 1: Başarısız testleri yaz** (sahte fd'ler 100, 101, …; `std::vector<int> closed`, `std::vector<uint32_t> evicted`)
  - `FbCache.InsertAndFind`: `insert(7,100); find(7)->fd==100; find(8)==nullptr`.
  - `FbCache.EvictsLeastRecentlyUsedAtCapacity`: kapasite 4; id 1..4 ekle, `find(1)` ile dokun, 5'i ekle → `evicted=={2}`, `closed=={101}`, `find(2)==nullptr`, `find(1)!=nullptr`.
  - `FbCache.EvictCallbackReceivesFbId` (callback `closer`'dan sonra çağrılır; sıra `closed.size()==1` anında doğrulanır).
  - `FbCache.ReinsertSameIdReplaces`: `insert(7,100); insert(7,101)` → eski fd kapatıldı, `evicted=={7}`, `find(7)->fd==101`, `size()==1`.
  - `FbCache.ClearClosesAllAndNotifies`: 3 giriş → `closed.size()==3`, `evicted.size()==3`, `size()==0`.
  - `FbCache.DestructorClosesWithoutCallback`: yıkımda `closed.size()==n`, `evicted` boş.
  - `FbCache.CloseCountEqualsInsertsMinusLive`: 100 ekleme, kapasite 4 → `closed.size()==96`.
- [ ] **Step 2: Çalıştır** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3` — Expected: derleme hatası (`fb_cache.hpp` yok).
- [ ] **Step 3: Gerçekle** (`std::list` + `unordered_map<uint32_t, list::iterator>`; `find` öne taşır). `insert` var olan id'yi önce `evict_one` yolundan geçirir.
- [ ] **Step 4: Çalıştır** — Run: `cd host && cmake --preset debug && timeout 300 cmake --build --preset debug && timeout 300 ctest --preset debug -R FbCache` — Expected: 7/7 PASS.
- [ ] **Step 5: Commit**
  ```bash
  git add host/CMakeLists.txt host/src/capture/fb_cache.* host/tests/unit/test_fb_cache.cpp
  git commit -m "feat(host): add LRU FbCache and maya_hw library wiring"
  ```

---

### Task 3: `KmsPlaneCapture`

**Files:**
- Create: `host/src/capture/kms_plane_capture.hpp`, `host/src/capture/kms_plane_capture.cpp`
- Test: bu görevde birim test yok (gerçek DRM gerekir). Davranış Task 8'in `hw` testlerinde kanıtlanır. Bu görevin doğrulaması: derleme + `-Werror` temiz.

**Interfaces:**
- Consumes: `DrmDevice::fd()`, `KmsPath`, `FbCache`, `FbMeta`.
- Produces: `Rect`, `CapturedFrame`, `KmsPlaneCapture` (sözleşme). `dmabuf_fd` önbelleğin sahipliğindedir ve `FrameLoop`'un `on_frame` çağrısı süresince geçerlidir; S07 tutmak isterse `dup()` etmelidir.

- [ ] **Step 1: İskeleti ve başlığı yaz, derle**
  Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3` — Expected: hata yok (kütüphane boş uygulamayla bile derlenir).
- [ ] **Step 2: Gerçekle `capture_current`**
  1. `drmModeGetPlane(plane_id)` → `fb_id`; `0` ise `Err(ENOENT,"plane has no framebuffer")`.
  2. `cache_.find(fb_id)` isabetse meta oradan, yoksa `drmModeGetFB2`: `handles[]` içindeki **ayrı ayrı** sıfırdan farklı handle'ları topla. Birden fazla farklı handle (veya `num_planes>1` farklı BO) → tüm handle'ları kapat ve `Err(ENOTSUP,"multi-buffer framebuffer: TearFree must be on")`.
  3. `drmPrimeHandleToFD(fd, handle, DRM_CLOEXEC, &dmabuf)`; **başarılı da başarısız da** her ayrı handle'ı `drmCloseBufferHandle` ile kapat; `last_gem_handle_` = ilk handle. `drmModeFreeFB2` her yolda.
  4. `cache_.insert(fb_id, dmabuf, meta)`.
  5. `SRC_X/Y/W/H`: `drmModeObjectGetProperties` + `drmModeGetProperty` ile ada göre oku (`>>16`); `drmModeFree*` her yolda (RAII sarmalayıcılar `unique_ptr` + özel silici).
  6. `poll`: `peek_fb_id()`; `== last_fb_id_` ise `nullopt`, değilse `capture_current` ve **başarıda** `last_fb_id_` güncellenir (hata sonraki vblank'te yeniden denenir).
  7. `invalidate()`: `cache_.clear()`, `last_fb_id_=0`.
  İpucu: yetkisiz çalıştırmada `GetFB2` `handles==0` döner; bu durum `Err(EPERM,"CAP_SYS_ADMIN required (run host/scripts/dev-setcap.sh)")` olur.
- [ ] **Step 3: Derle** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3 && timeout 300 ctest --preset debug` — Expected: 0 uyarı, mevcut + yeni birim testler geçer.
- [ ] **Step 4: Commit**
  ```bash
  git add host/src/capture/kms_plane_capture.*
  git commit -m "feat(host): add KmsPlaneCapture with zero-copy dmabuf export and handle hygiene"
  ```

---

### Task 4: `IRandr`, `VirtualOutput` durum mantığı (TDD) + xcb gerçeklemesi

**Files:**
- Create: `host/src/output/randr.hpp`, `host/src/output/virtual_output.hpp/.cpp`, `host/src/output/randr_xcb.hpp/.cpp`
- Test: `host/tests/unit/test_virtual_output.cpp`

**Interfaces:**
- Consumes: `DrmDevice::sysfs_card_path()`, `Config::connector`, `Result`.
- Produces: `Mode`, `OutputInfo`, `IRandr`, `make_xcb_randr`, `randr_name_for`, `VirtualOutputDeps`, `VirtualOutput` (sözleşme).

Tasarım kararları: `create(Config, DrmDevice, conn)` → `status_path = drm.sysfs_card_path()+"-"+connector+"/status"`, `randr = make_xcb_randr(conn)`, sonra `create(VirtualOutputDeps)`. Mod önbelleği `std::mutex` ile korunur (`on_randr_event` döngü iş parçacığından gelir).

`enable()` algoritması:
1. Zaten `connected` ve `crtc_active` ise `Ok()` (yazma yok).
2. `status`'a `on` yaz (açılamazsa `EACCES` → mesajda `host/packaging/udev/70-maya-mirror.rules` ve `video` grubu ipucu).
3. `connect_timeout` içinde `list_outputs()` ile `connected` olmasını bekle (`poll_interval`).
4. `mutter_grace` içinde `crtc_active` olmasını bekle (Mutter kendisi yapılandırabilir). Olmadıysa: eDP (`name` "eDP" ile başlayan, `crtc_active`) bul, tercih edilen modu (`preferred`, yoksa ilk) `enable_output(name, mode.id, edp.x+edp.width, edp.y)` ile aç.

`disable()`: `crtc_active` ise `randr.disable_output`, **sonra** `status`'a `off` yaz, `connect_timeout` içinde `connected==false` bekle. `connected()` sysfs `status` dosyasını okur (`"connected"`).

- [ ] **Step 1: Başarısız testleri yaz** (`FakeRandr : IRandr` çağrı günlüğü tutar; sahte `status` geçici dosyadır; zaman aşımları 1–5 ms)
  - `VirtualOutput.RandrNameMapping`: `"DP-5"→"DisplayPort-4"`, `"DP-1"→"DisplayPort-0"`, `"eDP-1"→""`, `"HDMI-A-1"→""`.
  - `VirtualOutput.EnableWritesOnThenWaitsForConnected`: fake çıktı 3. sorguda `connected` olur → `status` içeriği `"on"`, `enable().ok()`.
  - `VirtualOutput.EnableLetsMutterConfigure`: fake `status=on` sonrası kendiliğinden `crtc_active` → `enable_output` **çağrılmaz**.
  - `VirtualOutput.EnableConfiguresRightOfEdpWhenMutterDoesNot`: eDP `x=0,w=1920`, DP çıkışı modları `{640x480, 2944x1840 preferred}` → tam bir `enable_output("DisplayPort-4", <2944 modunun id'si>, 1920, 0)`.
  - `VirtualOutput.EnableIsIdempotent`: zaten aktif → `status` dosyasına yazılmadı (dosya değişmedi).
  - `VirtualOutput.EnableTimesOutWhenNeverConnected` → `ETIMEDOUT`.
  - `VirtualOutput.DisableDisablesRandrBeforeSysfsOff`: fake `disable_output` çağrıldığında `status` dosyasını okuyup kaydeder → kayıt `"on"` (henüz `off` değil); sonra dosya `"off"` ve `detect` hiç yazılmadı (`std::string::find("detect")==npos`).
  - `VirtualOutput.DisableIsIdempotentWhenAlreadyOff`.
  - `VirtualOutput.ConnectedReadsSysfs`: `"connected\n"`→true, `"disconnected\n"`→false, dosya yok→false.
  - `VirtualOutput.ModesAndCurrentMode`: bağlıyken fake listesindeki modlar döner; bağlı değilse `ENODEV`.
  - `VirtualOutput.SetTearfreeUsesEnumProperty`: `set_tearfree(true)` → fake `set_enum_property("DisplayPort-4","TearFree","on")`; `false` → `"off"`.
  - `VirtualOutput.ModeChangeCallbackFiresOnlyOnChange`: fake `output_changed` `"DisplayPort-4"` döner; mod 2944x1840→1472x920 olunca callback bir kez, aynı mod iki kez gelince ek çağrı yok; başka çıktı adı → callback yok.
  - `VirtualOutput.EnableFailsWithHintWhenStatusNotWritable`: `status` dosyası `0444` (root çalıştırılırsa test `GTEST_SKIP`) → `error().code==EACCES`, mesajda `"70-maya-mirror"` var.
  - `VirtualOutput.CreateRejectsUnmappableConnector` (`"eDP-1"`) → `EINVAL`.
- [ ] **Step 2: Çalıştır** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3` — Expected: derleme hatası.
- [ ] **Step 3: `VirtualOutput` gerçekle** (yukarıdaki algoritma; sysfs yazımı `open(O_WRONLY|O_CLOEXEC)` + tek `write`).
- [ ] **Step 4: Çalıştır** — Run: `cd host && timeout 300 cmake --build --preset debug && timeout 300 ctest --preset debug -R VirtualOutput` — Expected: tümü PASS.
- [ ] **Step 5: `randr_xcb.cpp` gerçekle** (birim testi yok; Task 8 hw testleri doğrular)
  - `list_outputs`: `xcb_randr_get_screen_resources` (yeniden probe; `_current` değil), çıktı başına `get_output_info`, `crtc` varsa `get_crtc_info` (x, y, mod). Mod yenileme hızı = `dot_clock / (htotal*vtotal)`; `preferred` = `get_output_info` modlarının ilk `num_preferred` tanesi.
  - `enable_output`: çıktının `crtcs` listesinden `num_outputs==0` olan boş CRTC; `xcb_randr_set_crtc_config(crtc, XCB_CURRENT_TIME, config_timestamp, x, y, mode, ROTATE_0, 1, &output)`. `disable_output`: aktif CRTC'ye mod `XCB_NONE`, çıktı yok.
  - `set_enum_property`: `xcb_randr_query_output_property` ile özelliği doğrula, **değer tipini belirle**: mevcut değer (`xcb_randr_get_output_property`) tip `XCB_ATOM_ATOM` format 32 ise `xcb_randr_change_output_property(type=ATOM, format=32, data=intern(value))`; `valid_values` içinde istenen atom yoksa veya tip ATOM değilse `Err(ENOTSUP)`. (xrandr çıktısı: `TearFree: auto / supported: off, on, auto`.) Tip belirsizse Context7 (`xcb-randr`) veya `xrandr.c` kaynağına bak.
  - `output_changed`: `response_type & 0x7f == randr_first_event + XCB_RANDR_NOTIFY` ve alt tip `OUTPUT_CHANGE`/`OUTPUT_PROPERTY` ise o çıktının adı; `randr_first_event + XCB_RANDR_SCREEN_CHANGE_NOTIFY` ise `"*"` (hangi çıktı olduğu belirsiz; `VirtualOutput` bunu kendi çıktısı olabilir sayıp modu yeniden sorgular). Diğer olaylar `nullopt`. `randr_first_event` `xcb_get_extension_data(conn,&xcb_randr_id)`'den.
  - Hata: `xcb_*_reply` null → `Err(EIO, error_code)`; bellek `free()` RAII.
- [ ] **Step 6: Tüm birim testler + derleme** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3 && timeout 300 ctest --preset debug` — Expected: 0 uyarı, hepsi PASS.
- [ ] **Step 7: Commit**
  ```bash
  git add host/src/output host/tests/unit/test_virtual_output.cpp
  git commit -m "feat(host): add VirtualOutput with IRandr seam and xcb-randr backend"
  ```

---

### Task 5: `FramePacer` saf durum makinesi (TDD)

**Files:**
- Create: `host/src/clock/frame_pacer.hpp`, `host/src/clock/frame_pacer.cpp`
- Test: `host/tests/unit/test_frame_pacer.cpp`

**Interfaces:**
- Produces: `PacerState`, `FrameKind`, `PacerAction`, `FramePacer` (sözleşme). Zaman µs (`uint64_t`), saat enjekte edilmez, olay zamanları parametredir.

Kurallar (spec [5] + kararlar):
- Durum: `state_`, `busy_`, `dirty_`, `pending_idr_`, `last_change_us_`.
- `Idle + on_damage(t)` → `Active`, `last_change_us_=t`, `arm_vblank`. `Active + on_damage` → boş eylem. Idle'da `on_vblank` → boş eylem.
- `Active + on_vblank(t, fb_changed)`:
  1. `fb_changed` → `last_change_us_=t`; `busy_` ise `dirty_=true` ve eylem boş; değilse `capture=Normal`.
  2. `fb_changed==false`: `dirty_ && !busy_` → `capture=Normal` (`dirty_` temizlenir). `pending_idr_ && !busy_` → `capture=Normal`, `force_idr`.
  3. Hiç capture yok, `!dirty_ && !busy_` ve `t - last_change_us_ >= refine_after_us` → `capture=Refinement`, `disarm_vblank`, `state_=Idle` (pending IDR varsa `force_idr` bu kareye biner).
  Capture üretilen karede `pending_idr_` ise `force_idr=true` ve bayrak temizlenir.
- `on_sender_busy(false)` her zaman boş eylem döner (capture bir sonraki vblank'te); **istisna:** `Idle && pending_idr_` → hemen `capture=Normal, force_idr`.
- `on_idr_requested()`: `Idle` → `!busy_` ise hemen `capture=Normal, force_idr` (vblank kurulmaz; döngü `t_vblank_us=now_us()` verir), busy ise `pending_idr_=true`. `Active` → `pending_idr_=true` (bir sonraki vblank'te, fb değişmese de).

- [ ] **Step 1: Başarısız testleri yaz** (yardımcı: `kVb=16712` µs, `step(pacer,n,changed)`)
  - `FramePacer.IdleProducesNoActions`: Idle'da `on_vblank(…,false)`, `on_vblank(…,true)`, `on_sender_busy(true/false)` → `arm=disarm=false`, `!capture`, `!force_idr`; `state()==Idle`.
  - `FramePacer.DamageActivatesAndArms`: `arm_vblank==true`, `!capture`, `state()==Active`; ikinci `on_damage` boş.
  - `FramePacer.SixtyChangesSixtyCaptures`: damage + 60 kez `on_vblank(t+i*kVb,true)` → tam 60 `Normal`, 0 refinement.
  - `FramePacer.UnchangedVblankBeforeThresholdIsSilent`: son değişimden 149999 µs → eylem yok; tam 150000 µs → `Refinement`.
  - `FramePacer.ExactlyOneRefinementThenIdle`: değişimden sonra 100 değişmeyen vblank → toplam tam 1 `Refinement`, o eylemde `disarm_vblank`, `state()==Idle`, sonraki vblank'ler boş.
  - `FramePacer.ChangeResetsRefinementTimer`: 140 ms sonra yeni değişim → refinement ilk değişimden 150 ms'de **gelmez**, ikinciden 150 ms sonra gelir.
  - `FramePacer.DamageAfterRefinementReactivates`: refinement sonrası `on_damage` → `arm_vblank`, `state()==Active`.
  - `FramePacer.BusyCoalescesChanges`: `busy(true)`, 5 değişimli vblank → capture yok; `busy(false)` → eylem boş; sonraki ilk vblank (fb_changed=false bile) → tam 1 `Normal`; ardından tekrar yok.
  - `FramePacer.BusyDefersRefinement`: değişim, 150 ms geçsin, `busy(true)` → refinement yok; `busy(false)` + vblank → `Refinement`.
  - `FramePacer.BusyForeverNoCapture`: `busy(true)` ve 1000 değişimli vblank → hiç capture yok, `state()==Active`.
  - `FramePacer.IdrOnStaticScreenIdleSingleFrame`: Idle'da `on_idr_requested()` → `capture==Normal`, `force_idr`, `arm_vblank==false`, `state()==Idle`; ikinci kare yok.
  - `FramePacer.IdrWhileActiveWaitsForNextVblank`: Active, fb değişmeyen vblank → `Normal` + `force_idr`; sonraki kare `force_idr=false`.
  - `FramePacer.IdrWhileBusyDeferred`: Idle + busy + IDR → eylem boş; `busy(false)` → `Normal`+`force_idr`.
  - `FramePacer.ForceIdrOnChangedFrame`: Active + IDR + `fb_changed` vblank → aynı karede `force_idr`.
- [ ] **Step 2: Çalıştır** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3` — Expected: derleme hatası.
- [ ] **Step 3: Gerçekle** (yukarıdaki kural listesi tek karar kaynağıdır).
- [ ] **Step 4: Çalıştır** — Run: `cd host && timeout 300 cmake --build --preset debug && timeout 300 ctest --preset debug -R FramePacer` — Expected: 14/14 PASS.
- [ ] **Step 5: Commit**
  ```bash
  git add host/src/clock/frame_pacer.* host/tests/unit/test_frame_pacer.cpp
  git commit -m "feat(host): add FramePacer pure state machine (idle/active, refinement, backpressure, IDR)"
  ```

---

### Task 6: `vblank_util` (TDD) + `FrameLoop`

**Files:**
- Create: `host/src/clock/vblank_util.hpp/.cpp`, `host/src/clock/frame_loop.hpp/.cpp`
- Test: `host/tests/unit/test_vblank_util.cpp` (`FrameLoop` gerçek donanım ister, Task 8'de doğrulanır)

**Interfaces:**
- Consumes: `FramePacer` (Task 5), `KmsPlaneCapture` (Task 3), `DrmDevice::fd()`, `KmsPath::crtc_index`.
- Produces: `vblank_type_flags`, `vblank_retry_delay_us`, `LoopStats`, `FrameLoopCallbacks`, `FrameLoopOptions`, `FrameLoop` (sözleşme).

- [ ] **Step 1: `test_vblank_util.cpp` başarısız testleri yaz**
  - `VblankFlags.IndexZeroHasNoFlags` (`==0`), `IndexOneUsesSecondary` (`==DRM_VBLANK_SECONDARY`), `HigherIndexUsesHighCrtcBits` (`vblank_type_flags(3)==((3u<<DRM_VBLANK_HIGH_CRTC_SHIFT)&DRM_VBLANK_HIGH_CRTC_MASK)`). (S01 `vblank_probe.c` ile aynı mantık.)
  - `VblankRetry.RetriesEbusyEvery50ms`: `(EBUSY,0)`, `(EBUSY,1'999'999)` ve `(EBUSY,2'000'000)` → `50000`.
  - `VblankRetry.GivesUpAfterTwoSeconds`: `(EBUSY,2'000'001)` → `nullopt`.
  - `VblankRetry.OtherErrorsAreFatal`: `(EINVAL,0)`, `(ENODEV,0)` → `nullopt`.
- [ ] **Step 2: Çalıştır** — Expected: derleme hatası. Sonra gerçekle ve `ctest --preset debug -R 'VblankFlags|VblankRetry'` → PASS.
- [ ] **Step 3: `FrameLoop` gerçekle** (`frame_loop.cpp`)
  - **Bağlantılar:** `events_conn` yalnızca olaylar içindir; `VirtualOutput` istekleri **ayrı bir xcb bağlantısı** kullanır (aynı bağlantıda cevap beklerken olaylar xcb'nin iç kuyruğuna girer ve epoll uyanmaz). `create`: `xcb_damage_query_version`, `xcb_damage_create(root, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY)`, `xcb_randr_select_input(root, SCREEN_CHANGE|OUTPUT_CHANGE|CRTC_CHANGE|OUTPUT_PROPERTY)`. `epoll`'a: xcb fd, DRM fd, `eventfd`, `timerfd` (vblank yeniden deneme).
  - **Damage:** olay geldiğinde alan `output_rect` ile kesişiyorsa `pacer.on_damage`; kesişmiyorsa hemen `xcb_damage_subtract(None,None)` ile yeniden kur ve yok say. Kesişen olayda **subtract Idle'a dönüşte** yapılır (NON_EMPTY seviyesi tek olay verir, Aktifken ek uyanış olmaz). Subtract refinement capture'dan **önce** çağrılır. Doğrulama Task 8'de: Idle→Active geçişi çalışmazsa `RAW_RECTANGLES`'a düş ve plana not düş.
  - **vblank:** kurma `drmWaitVBlank{type=DRM_VBLANK_RELATIVE|DRM_VBLANK_EVENT|vblank_type_flags(idx), sequence=1, signal=this}`; olay `drmHandleEvent` (`version=2`, `vblank_handler`). `EBUSY` → `vblank_retry_delay_us` ile `timerfd`'i kur, başarısızsa `run` `Err(ETIMEDOUT)` ile çıkar. Zaman damgası `DRM_CAP_TIMESTAMP_MONOTONIC` ise olaydan, değilse `now_us()`. **Yeniden kurma, pacer kararından sonra yapılır** ve `disarm_vblank` varsa yapılmaz: böylece Idle'a dönüşte bekleyen artık olay kalmaz (`wakeups_idle==0` kriteri bunu denetler).
  - **Vblank işleyici:** `fb = capture.peek_fb_id()`; `fb_changed = fb != last_fb_`; `fb_unique` için görülen id kümesi (kullanılan `unordered_set`, sınırlı); `pacer.on_vblank`. Capture eylemi → `capture.capture_current(t)` → `on_frame(frame, kind, force_idr)`; hata → `capture_errors++`, log, **kare yok** (pacer durumu değişmez, sonraki vblank yeniden dener). `RandR` olayı → `capture.invalidate()` ve `on_randr_event`.
  - **eventfd:** `set_sender_busy`/`request_idr` atomik bayrak + `eventfd` yazar; döngü bayrakları okuyup `pacer.on_sender_busy/on_idr_requested` çağırır. Idle'da IDR kare `t_vblank_us=now_us()` ile gönderilir.
  - **Sayaçlar:** `wakeups_total` her `epoll_wait` dönüşü. **`wakeups_idle` = pacer Idle iken uyanıp Idle kalan** uyanışlar (Active'e geçiren geçerli XDamage uyanışı ve IDR kare "faydalı" sayılır, `damage_events` ayrıca tutulur). `on_state_change` her durum değişiminde bir kez.
  - **İş parçacığı:** `start()` iş parçacığını açar; başında `realtime` ise `pthread_setschedparam(SCHED_FIFO, 10)`, `EPERM` ise `setpriority(PRIO_PROCESS, gettid(), -10)`, o da olmazsa uyarı logla (hangisi uygulandıysa `INFO`).
  - **Çıkış:** xcb bağlantı hatası (`xcb_connection_has_error`, fd `EPOLLHUP`) → `Err(EPIPE)`. `stop()` eventfd ile uyandırıp birleştirir ve döngü çıkış durumunu döner.
- [ ] **Step 4: Derle + tüm birim testler** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3 && timeout 300 ctest --preset debug` — Expected: 0 uyarı, hepsi PASS.
- [ ] **Step 5: Commit**
  ```bash
  git add host/src/clock/vblank_util.* host/src/clock/frame_loop.* host/tests/unit/test_vblank_util.cpp
  git commit -m "feat(host): add FrameLoop (epoll XDamage+vblank+eventfd) and vblank retry policy"
  ```

---

### Task 7: udev taslağı, `dev-setcap.sh`, `gen_activity.sh` (kullanıcı onayı gerekir)

**Files:**
- Create: `host/packaging/udev/70-maya-mirror.rules`, `host/scripts/dev-setcap.sh`, `host/scripts/gen_activity.sh`

**Interfaces:**
- Produces: `dev-setcap.sh <build-dir> [binary…]` (varsayılan: `maya_capture_smoke maya_hw_tests`); `gen_activity.sh scroll|stop` (`scroll`: DP-5 bölgesinde `xterm -geometry` ile `yes` çalıştırır, PID dosyasını `$XDG_RUNTIME_DIR/maya-activity.pid`'e yazar; `stop`: öldürür). Her iki betik `set -euo pipefail`, `shellcheck` temiz.

- [ ] **Step 1: Kural taslağı** (`70-maya-mirror.rules`; başlık yorumunda taslak olduğu, S11'in tamamlayacağı ve geri alma yazılı):
  ```
  SUBSYSTEM=="drm", KERNEL=="card[0-9]*-DP-[0-9]*", ATTRS{vendor}=="0x1002", \
    RUN+="/bin/chgrp video /sys%p/status", RUN+="/bin/chmod g+w /sys%p/status"
  ```
  `udevadm verify host/packaging/udev/70-maya-mirror.rules` temiz olmalı (kart numarası kuralda yok; konnektör adı yalnızca `DP-*` desenidir).
- [ ] **Step 2: `dev-setcap.sh`**: başlıkta ne yaptığı ve geri alma (`sudo setcap -r <binary>`) yazılı; `sudo setcap cap_sys_admin,cap_sys_nice+ep` uygular, ardından `getcap` basar; binary yoksa hata. Betik **kendi başına sudo'yu sessizce çağırmaz**, kullanıcıya komutu gösterip `read -p` ile onay ister.
- [ ] **Step 3: `gen_activity.sh`** — `xterm` kurulu (`/usr/bin/xterm`). Konum: `-geometry +2000+100` (eDP 1920 genişliğinin sağı = DP-5 bölgesi).
- [ ] **Step 4: Doğrula** — Run: `shellcheck host/scripts/*.sh && udevadm verify host/packaging/udev/70-maya-mirror.rules` — Expected: temiz.
- [ ] **Step 5: Commit**
  ```bash
  git add host/scripts host/packaging/udev
  git commit -m "feat(host): add dev udev rule draft, setcap script and activity generator"
  ```
- [ ] **Step 6: KULLANICI ONAYI GEREKEN sistem adımları** (orkestra şefi kullanıcıya sorar; uygulayıcı çalıştırmaz)

  | Adım | Komut | Geri alma |
  |---|---|---|
  | `video` grubuna ekle (`id -nG` içinde `video` yok) | `sudo usermod -aG video $USER` + oturumu kapat/aç (geçici: `sg video -c '<komut>'`) | `sudo gpasswd -d $USER video` |
  | udev kuralını kur | `sudo install -m644 host/packaging/udev/70-maya-mirror.rules /etc/udev/rules.d/ && sudo udevadm control --reload && sudo udevadm trigger --action=add --subsystem-match=drm` | `sudo rm /etc/udev/rules.d/70-maya-mirror.rules && sudo udevadm control --reload && sudo udevadm trigger --subsystem-match=drm` (izin reboot'ta da sıfırlanır) |
  | Doğrula | `ls -l /sys/class/drm/card*-DP-5/status` → grup `video`, `g+w` | — |
  | `setcap` (Task 8 derlemesinden sonra, her yeniden derlemede tekrar) | `host/scripts/dev-setcap.sh host/build/debug` | `sudo setcap -r host/build/debug/maya_capture_smoke host/build/debug/maya_hw_tests` |

  ASan'lı ikili `setcap` altında yükleme sorunu çıkarırsa `relwithdebinfo-hw` presetiyle devam edilir (Task 8).

---

### Task 8: Donanım testleri (`hw`), ölçüm kaydı ve kapanış

**Files:**
- Modify: `host/CMakeLists.txt` (varsa `tests/hw/CMakeLists.txt` eklenir), `host/CMakePresets.json` (`debug-hw`, `relwithdebinfo-hw` test presetleri: `filter.include.label = "hw"`, `execution.timeout = 300`, `outputOnFailure`)
- Create: `host/tests/hw/CMakeLists.txt`, `host/tests/hw/hw_common.hpp`, `host/tests/hw/capture_smoke.cpp`, `host/tests/hw/test_hw.cpp`, `docs/olcumler/S06-capture-smoke.md`
- Modify: `sessions/ilerleme.md` (S06 ✅ + kayıt), `docs/superpowers/plans/…` (gerekirse sapma notu)

**Interfaces:**
- Consumes: Task 1–7 (`DrmDevice`, `VirtualOutput`, `KmsPlaneCapture`, `FrameLoop`, betikler).
- Produces: hedefler `maya_capture_smoke` (düz çalıştırılabilir), `maya_hw_tests` (GoogleTest, `gtest_discover_tests(... DISCOVERY_MODE PRE_TEST PROPERTIES LABELS hw TIMEOUT 120)`), ctest testi `capture_smoke` (`LABELS hw TIMEOUT 120`, `RESOURCE_LOCK virtual_output`; hw testleri birbirini bekler).

`hw_common.hpp`: bağlayıcı adı `getenv("MAYA_TEST_CONNECTOR")` yoksa `"DP-5"`; iki xcb bağlantısı (`xcb_connect(nullptr,…)`, biri istek biri olay); `open_all()` yardımcıları; `OutputGuard` (RAII; yıkımda `disable()` çağırır, böylece **her çıkışta çıkış KAPALI kalır**); `count_fds()` = `/proc/self/fd` girdi sayısı. `status` yazılamıyorsa test **FAIL** olur (SKIP değil) ve Task 7 adımlarını gösterir.

- [ ] **Step 1: Preset ve CMake bağlantısı.** `ctest --preset debug -L hw` presetin `exclude hw` filtresi yüzünden **sıfır test** çalıştırır; bu yüzden `debug-hw` eklenir.
  Run: `cd host && cmake --preset debug && timeout 300 cmake --build --preset debug 2>&1 | tail -3 && timeout 60 ctest --preset debug` — Expected: hw testleri varsayılan çalıştırmada **yok**, birimler PASS.
- [ ] **Step 2: `test_hw.cpp` (GoogleTest) — önce yaz, hepsi hw ortamı ister**
  - `HwVirtualOutput.EnableDisableFiveCycles`: 5 tur: `enable()` ok → `connected()` true → `modes()` içinde `2944x1840` → `set_tearfree(true)` ok → `disable()` ok → `connected()==false`. Bitişte çıkış kapalı.
  - `HwVirtualOutput.CaptureAfterDisableFailsCleanly` (İnceleme 3): açık + capture çalışırken `disable()`; sonra `capture_current` `Err` döner (abort yok); `count_fds()` başlangıç ±2.
  - `HwCapture.FbSizeEqualsModeWithTearFree`: `enable`, `set_tearfree(true)`, 1.5 s bekle, `resolve` + `KmsPlaneCapture::create`, `capture_current` → `width/height == current_mode()`, `num_planes==1`, `src=={0,0,w,h}`; `fourcc/modifier` stdout'a basılır (beklenen XR24 ve `0x0200000010401b04`, **assert yalnızca** `num_planes==1` ve boyut).
  - `HwCapture.TearFreeToggleInvalidatesCache` (İnceleme 1) ve `HwCapture.RejectsMultiPlaneFbWhenTearFreeOff` (İnceleme 2): `set_tearfree(false)` → `invalidate()` → `capture_current` `ENOTSUP`; `set_tearfree(true)` → `invalidate()` → yeniden başarılı ve boyut moda eşit. Her durumda sonunda TearFree on'a geri döner.
  - `HwCapture.NoFdLeak1000Captures`: ısınma 5 yakalama, `base=count_fds()`; 1000 tur `invalidate(); capture_current()` (her tur gerçek `GetFB2`+`PrimeHandleToFD`+close); sonda `abs(count_fds()-base) <= 2`; `last_gem_handle()` tüm turlarda ilk değerin en fazla 4 üstünde (GEM handle sızıntısı sayacı: sızıntı olsaydı handle numarası artardı).
- [ ] **Step 3: `capture_smoke.cpp`** (argümanlar `--idle-seconds 10 --scroll-seconds 10`)
  1. Çıkışı aç, TearFree on, `FrameLoop` başlat (`on_frame` yalnızca sayar ve `width/height==current_mode` doğrular).
  2. **Idle penceresi:** `on_state_change` ile pacer `Idle` olup ≥1 s Idle kaldıktan sonra (en çok 30 s bekle, olmazsa FAIL "desktop never settles") 10 s ölç: `delta(wakeups_idle)` **0** olmalı. `delta(wakeups_total)`, `damage_events`, `vblanks` da basılır.
  3. **Scroll penceresi:** `gen_activity.sh scroll` (child), 10 s: `fb_changes/10` değeri **58.0–60.5** aralığında olmalı; basılır: FB/s, benzersiz `fb_id` (`fb_unique`), format/modifier, `frames_captured`, `capture_errors==0`.
  4. Betiği durdur, ~1 s sonra pacer'ın tekrar Idle'a döndüğünü doğrula. `OutputGuard` çıkışı kapatır. Kriter ihlalinde çıkış kodu ≠ 0, özet satırı `SMOKE PASS|FAIL` basılır.
- [ ] **Step 4: Derle** — Run: `cd host && timeout 300 cmake --build --preset debug 2>&1 | tail -3` — Expected: 0 uyarı.
- [ ] **Step 5: KULLANICI İLE (Task 7 Step 6 sonrası): setcap ve donanım koşusu**
  Run: `host/scripts/dev-setcap.sh host/build/debug` (kullanıcı onaylar), sonra `cd host && timeout 400 ctest --preset debug-hw --output-on-failure` — Expected: `capture_smoke`, `HwVirtualOutput.*`, `HwCapture.*` PASS; çıktıda `SKIPPED` yok; `ctest` sonrası `cat /sys/class/drm/card*-DP-5/status` → `disconnected`.
  ASan/setcap sorunu olursa: `cmake --preset relwithdebinfo && cmake --build --preset relwithdebinfo`, setcap'i o dizine uygula, `ctest --preset relwithdebinfo-hw`.
- [ ] **Step 6: Tüm birim testler iki presetle** — Run: `cd host && timeout 600 ctest --preset debug && cmake --preset release && timeout 300 cmake --build --preset release && timeout 600 ctest --preset release` — Expected: tümü PASS (ASan/UBSan temiz). `clang-format --dry-run --Werror $(git ls-files 'host/**/*.cpp' 'host/**/*.hpp')` temiz.
- [ ] **Step 7: Ölçüm kaydı ve kapanış.** `docs/olcumler/S06-capture-smoke.md`: tarih, komutlar, ham sayılar (FB/s, `fb_unique`, format/modifier, idle `wakeups_idle`, `wakeups_total`, `damage_events`, sızıntı sayıları, 5 döngü sonucu, kararlı `SCHED_FIFO` mı nice mi uygulandı). `sessions/ilerleme.md`: S06 ✅, kalıcı bilgiler tablosuna "yakalama API'si, setcap/udev durumu", kayıt şablonu (kurulan udev kuralı + geri alma komutları, `video` grubu).
- [ ] **Step 8: Commit**
  ```bash
  git add host/CMakeLists.txt host/CMakePresets.json host/tests/hw docs/olcumler/S06-capture-smoke.md sessions/ilerleme.md
  git commit -m "test(host): add hw capture_smoke, leak and virtual output cycle tests; record S06"
  ```

---

## Öz İnceleme
- **Spec kapsamı:** [2] Task 1; [3] Task 4 (+udev Task 7); [4] Task 2–3; [5] Task 5; [6] Task 6; [7] Task 7–8. Çıkış ölçütleri: birimler (Task 1–6, 8/6), `capture_smoke` kriterleri (Task 8/3), sızıntı (8/2), 5 döngü (8/2), commit'ler (görev başına).
- **Tür tutarlılığı:** `KmsPath::crtc_index` `uint32_t` (Task 1) → `vblank_type_flags(uint32_t)` (Task 6). `FbCache::find` `const Entry*` Task 2'de tanımlı, Task 3 kullanır. `PacerAction`/`FrameKind` Task 5 → Task 6 `on_frame`. `OutputInfo.current_mode` `std::optional<Mode>` her yerde.
- **Boşluk taraması:** `FrameLoop` ve `randr_xcb` birim testsizdir (gerçek sistem); davranışları hw testleriyle bağlanmıştır. PNG dökümü (`--dump`) yazılmaz (spec yalnızca "gerekirse" der).

## Spec'ten Sapmalar / Açık Sorular (kullanıcı onayına)
1. **Test presetleri:** S05 presetleri `hw` etiketini dışladığı için `ctest --preset debug -L hw` sıfır test çalıştırır. Çıkış ölçütündeki komut yerine `ctest --preset debug-hw` kullanılır (eşdeğer niyet).
2. **`wakeups_idle` tanımı:** G3'e göre durağan masaüstünde bile kısa XDamage patlamaları olur. Bu yüzden `wakeups_idle`, Idle'da uyanıp Idle kalan (Active'e geçirmeyen) uyanışlardır. Geçerli XDamage uyanışı `damage_events`'te ayrı raporlanır. Spec'in "durağan ekranda `wakeups_idle == 0`" ölçütü bu tanımla sınanır.
3. **`KmsPlaneCapture` ek yöntemleri:** `peek_fb_id()`, `capture_current()`, `invalidate()`, `last_gem_handle()`. Gerekçe: pacer'ın `fb_changed` bilgisine ve fb değişmese de (iyileştirme/IDR) kare üretmeye ihtiyacı var. `poll()` spec'teki gibi korunur. `FbCache` yalnızca fd değil `FbMeta` de saklar (önbellek isabetinde meta gerekli).
4. **İki xcb bağlantısı:** `VirtualOutput` (istek/cevap) ve `FrameLoop` (olaylar) ayrı bağlantı kullanır. `create(Config, DrmDevice&, xcb_connection_t*)` imzası aynı kalır, hostd (S08) ikinci bağlantıyı `FrameLoop`'a verir.
5. **Idle'da IDR:** kare türü `Normal` + `force_idr`, `t_vblank_us=now_us()` (vblank kurulmaz). Spec "refinement gibi tek kare" der, `REFINEMENT` bayrağı bir anahtar kareye uygun düşmediği için `Normal` seçildi.
6. **XDamage:** `REPORT_LEVEL_NON_EMPTY` + Idle'a dönüşte `subtract`. Çalışmazsa `RAW_RECTANGLES`'a düşülür (Task 8'de ölçülür).
7. **Kullanıcı adımları:** `video` grubu, udev kuralı, her derlemede `setcap` (Task 7 Step 6). Eksik sistem paketi **yok**.
