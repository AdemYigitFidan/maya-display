# S08 Host — Taşıma + Kontrol + İmleç + Session Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Amaç:** `maya-hostd`'yi çalışan bir daemon yapmak: adb tüneli, el sıkışma, geri basınçlı ≤ 64 KB parçalı video gönderimi, ayrı kanalda imleç, saat senkronu ve CSV istatistik. Sonuç: `maya-hostd --foreground --no-adb` + `maya-testrecv` ile 10 dakika kesintisiz akış.

**Mimari:** Yeni `maya_transport` statik kütüphanesi (`src/transport`, `src/control`, `src/cursor`, `src/daemon` — `main.cpp` hariç). Saf mantık (adb çerçeveleme, NTP, `map_cursor`, un-premultiply, durum makinesi, retry kapısı, link sınıfı) donanımsız TDD ile; soket parçaları `socketpair`/sahte adb server ile; donanıma bağlı parçalar (`CursorTracker`, `StreamPipeline`, `Session`) `-L hw` testleriyle. Capture/encode S06–S07 API'leri aynen kullanılır; S06/S07'den devreden maddeler ilgili görevlere testle gömülüdür.

**Tech Stack:** C++20, epoll/eventfd/timerfd, xcb-xfixes, xcb-xinput, GoogleTest. FFmpeg/GStreamer ürün koduna girmez. `adb` CLI yalnızca `ensure_server` içinde bir kez `posix_spawn` ile (`adb start-server`).

**Spec:** `sessions/S08-host-tasima-kontrol-imlec.txt` ([2]–[8], YAPILMAYACAKLAR, KURALLAR, ÇIKIŞ ÖLÇÜTLERİ bağlayıcı). Kararlar: `karar.md` K-06, K-11, K-12, K-13, K-14, K-22, K-07/K-08; sözleşme `sessions/planlama.md` §3, §3.4; devirler `sessions/ilerleme.md` S06/S07/S09 "Açık sorunlar".

## Global Constraints

- Her commit mesajı İngilizce, görev başına bir commit; her commit şu satırla biter: `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- C++20, CMake ≥ 3.28, Ninja, GoogleTest. `-Wall -Wextra -Werror -Wconversion -Wsign-conversion`. Kod, test adı, tanımlayıcı, commit İngilizce; belgeler ve plan Türkçe.
- Yasaklar: CPU piksel kopyası, NVENC/dGPU, debugfs, DKMS, ürün kodunda FFmpeg/GStreamer, **kodlanmış P-karesi atmak** (geri basınç kodlamadan önce, K-14), `adb` CLI'ı süreç olarak çağırmak (`start-server` istisnası), tablet→PC girdi.
- Portlar: video `27183`, kontrol `27184`, `127.0.0.1`'de dinlenir (`MAYA_PORT_VIDEO/CONTROL`; `Config.video_port/control_port`). `TCP_NODELAY`. Video `SO_SNDBUF = 2 × p_cap(link)`: USB 2 native 196608, USB 3 native 512000 bayt.
- Video yazma parçası ≤ 65536 bayt (24 B başlık dahil, tek `writev`/`sendmsg`). Uçuşta en fazla 1 kare. Sender tamponu 2 MiB, önceden ayrılmış; sıcak yolda kare başı tahsis yok.
- Protokol `protocol/maya_proto.h` + `maya_proto_codec.hpp` + `PROTOCOL.md`; yeni sabit/yapı eklenmez. Bilinmeyen tip atlanır, `n_samples ≤ 32`, `n_refresh ≤ 8`, `n_codecs ≤ 8` kırpılır, kısa HELLO/CONFIG → `BYE(INTERNAL)` + kapat, `proto_version != 1` → `BYE(VERSION)`.
- IDR isteği iş parçacıkları arası **yalnızca `FrameLoop::request_idr()`** ile. `on_encoded` yakalama iş parçacığında çalışır; `EncodedFrame` span'ı yalnızca callback boyunca geçerli.
- Kapatma sırası: `FrameLoop::stop` → `FbCache.set_on_evict({})` → `EncodePipeline` → converter → encoder → `VaContext`.
- RC profili `make_rc_config(w, h, link)`; USB 2.0 **referans**, bilinmeyen/algılanamayan bağlantı → Usb2 (log uyarısı).
- Sistem değişikliği (setcap, sysfs, `/etc`, apt) yalnızca kullanıcı onayıyla; her adım `[KULLANICI]` etiketli, komut + geri alma yazılı.
- hw testleri: `cd host && sg video -c 'ctest --preset relwithdebinfo-hw --output-on-failure -R <ad>'` (zamanlama için relwithdebinfo; işlevsel için `debug-hw`). **Durağan masaüstü** (Claude CLI göstergesi pacer'ı Aktif tutar). Testler sonunda sanal çıkış KAPALI ve `adb reverse --list` boş olmalı.
- Ölçümler `docs/olcumler/` altına tarih, komut, ham sayılarla. Kütüphane soruları (xcb-xfixes/xinput, adb protokolü) için Context7.

## Review Focus

Spec'in ima ettiği ama görev testlerinin ana akışı dışında kalan, kullanıcıyı en çok etkileyecek durumlar (en olası ilk). Her satırın testi sahibi görevdedir.

1. **Tablet ortasında çekilirse (USB sökme, uygulama ölümü):** yazma `EPIPE` ile `SIGPIPE` ölümü olmamalı, daemon başa dönüp yeni istemci beklemeli, sanal çıkış kapanmalı. Test: Task 3 (`PeerCloseMidFrameNoSigpipe`), Task 7 (`Streaming+ClientGone→Teardown`), Task 11 (`HostdSignals`).
2. **Eski `maya-hostd` / başka süreç portu tutuyor (`EADDRINUSE`) veya adb'de cihaz yok / `unauthorized` / birden çok cihaz:** net hata mesajı + çıkış kodu ≠ 0 (port), boş döngü yok (cihaz bekleme geri çekilmeli), `unauthorized` için kullanıcıya ipucu. Test: Task 2 (`ListenTwiceReportsPort`), Task 1 (`DevicesL_Unauthorized`), Task 7 (`select_device`).
3. **Düşmanca/bozuk istemci:** HELLO hiç gelmez (el sıkışma zaman aşımı 5 s), `n_samples=200`, kısa HELLO, bilinmeyen devasa tip, kontrol soketinde okunmayan yazma (kuyruk sınırsız büyümemeli). Test: Task 5.
4. **Saat senkronu aykırı değerleri:** negatif RTT, `t3 < t0`, ilk PONG'dan önce gelen STATS, istemci saati sıfırlanması. Gecikme satırı üretilmemeli (yanlış sayı yazılmamalı). Test: Task 4.
5. **Kontrol soketi dolu iken imleç/PING fırtınası:** `CURSOR_POS` en-son-kazanır, `PING`/`CONFIG` kaybolmaz, kontrol iş parçacığı yakalama iş parçacığını bloklamaz. Test: Task 5 (`CursorPosLatestWins`), Task 6.

## Dosya Yapısı (`host/` altında)

| Dosya | Sorumluluk |
|---|---|
| `src/transport/adb_client.{hpp,cpp}` | adb server protokolü: çerçeveleme, `version/devices/reverse/shell/track_devices/ensure_server` |
| `src/transport/stream_server.{hpp,cpp}` | Video+kontrol dinleyicileri, tek istemci, `SO_SNDBUF`, `TCP_NODELAY` |
| `src/transport/video_sender.{hpp,cpp}` | Tek kareli kuyruk, ≤64 KB parçalı yazma, meşgul/boş sinyali, sayaçlar |
| `src/control/clock_sync.{hpp,cpp}` | NTP matematiği, `ClockSync`, `PingSchedule` (saf) |
| `src/control/stats_csv.{hpp,cpp}` | `FrameMetaRing`, STATS→satır dönüşümü, `StatsCsvWriter` iş parçacığı |
| `src/control/control_channel.{hpp,cpp}` | Kontrol soketi: HELLO/CONFIG/PING/PONG/STATS/REQUEST_IDR/BYE, giden kuyruk |
| `src/cursor/cursor_math.{hpp,cpp}` | `map_cursor`, `unpremultiply_argb`, `shape_hash`, `MotionCoalescer` (saf) |
| `src/cursor/cursor_tracker.{hpp,cpp}` | X olay iş parçacığı: XFixes + XI2 → `CURSOR_SHAPE/POS` |
| `src/daemon/link_detect.{hpp,cpp}` | sysfs → `LinkClass`; `select_device` |
| `src/daemon/session_state.{hpp,cpp}` | `SessionFsm`, `IdrRetryGate`, `evaluate_hello` (saf) |
| `src/daemon/stream_pipeline.{hpp,cpp}` | capture+converter+encoder+pipeline+loop kur/yık (doğru sırayla) |
| `src/daemon/session.{hpp,cpp}`, `cli.{hpp,cpp}`, `main.cpp` | Bileşenleri bağlar; CLI |
| `src/output/randr_event_worker.{hpp,cpp}` | RandR olaylarını worker iş parçacığında işler |
| `tests/unit/fake_adb_server.hpp` + `test_*.cpp` | Birim testler (glob ile `maya_tests`) |
| `tests/hw/{test_session_hw.cpp, hostd_local_10min.cpp, backpressure.cpp}` | hw testleri |

---

### Task 1: AdbClient + sahte adb server + `maya_transport` kütüphanesi

**Files:**
- Create: `host/src/transport/adb_client.{hpp,cpp}`, `host/tests/unit/fake_adb_server.hpp`, `host/tests/unit/test_adb_client.cpp`
- Modify: `host/CMakeLists.txt` (yeni `maya_transport`: glob `src/transport|control|cursor|daemon/*.cpp` hariç `main.cpp`; PUBLIC `maya_encode maya_hw PkgConfig::MAYA_xcb_xfixes MAYA_xcb_xinput Threads`; `maya_tests` buna bağlanır; `maya-hostd` buna bağlanır)

**Interfaces:**
- Produces:
```cpp
struct AdbDevice { std::string serial, state, usb, product, model; };   // usb = "1-2" (usb: öneki atılmış)
struct AdbOptions { std::string host = "127.0.0.1"; uint16_t port = 5037; std::string adb_path; int io_timeout_ms = 2000; };
std::string adb_frame(std::string_view payload);                     // "%04x" + payload
class AdbClient {
 public:
  explicit AdbClient(AdbOptions);
  Result<void> ensure_server();                       // bağlanamazsa 1 kez `adb start-server` (posix_spawn), sonra yeniden dene
  Result<std::string> version();                      // host:version → "0029"
  Result<std::vector<AdbDevice>> devices();           // host:devices-l
  Result<void> reverse_add(const std::string& serial, const std::string& remote, const std::string& local);
  Result<std::string> reverse_list(const std::string& serial);   // reverse:list-forward
  Result<void> reverse_remove_all(const std::string& serial);    // reverse:killforward-all
  Result<std::string> shell(const std::string& serial, const std::string& cmd);  // shell: v1, EOF'a kadar
  Result<void> track_devices(const std::function<void(std::vector<AdbDevice>)>&, const std::atomic<bool>& stop);
};
```
- Consumes: `Result`, `UniqueFd`.

Tel formatı (Context7 `services.md`/`commandline.cpp` ile doğrulandı): istek `%04x`+metin; yanıt `OKAY` | `FAIL`+`%04x`+mesaj. `host:version`/`devices-l`/`track-devices` yanıtı `OKAY`+`%04x`+veri. `host:transport:<s>` → `OKAY`, sonra aynı soket cihaza gider. `reverse:forward:…` → `OKAY`, ardından **isteğe bağlı** length-prefixed dize (çözülmüş port; `tcp:27183` için boş/`0000` olabilir, EOF olabilir): okuma ≤ 200 ms'lik toleranslı olmalı. `track-devices` her güncellemeyi `%04x`+tam liste olarak yollar (boş liste = `0000`).

- [ ] **Step 1: `FakeAdbServer` yaz** (`tests/unit/fake_adb_server.hpp`): rastgele portta dinler; senaryo = sıralı `{expect_request, reply_bytes, close_after}` listesi; her istek `requests()` ile okunur; `drop_after_bytes(n)` ile bağlantı kopması simüle eder. Kendi testi: `FakeAdbServerTest.RecordsRequestsInOrder`.
- [ ] **Step 2: Başarısız testler** (`test_adb_client.cpp`):
  - `AdbFrame.PrefixesHexLength`: `adb_frame("host:version") == "000chost:version"`.
  - `AdbClient.VersionParsesPayload`: fake `OKAY0004` `0029` → `"0029"`.
  - `AdbClient.FailCarriesMessage`: `FAIL0013device unauthorized`... (uzunluk hex'i metne uysun) → `!ok`, `error().message == "device unauthorized"`.
  - `AdbClient.DevicesL_ParsesFields`: yük `"HA2A6G5W              device usb:1-2 product:TB373FU model:Lenovo_TB373FU device:TB373FU transport_id:3\n"` → tek cihaz `{serial "HA2A6G5W", state "device", usb "1-2", product "TB373FU", model "Lenovo_TB373FU"}`.
  - `AdbClient.DevicesL_Unauthorized`: `"XYZ unauthorized usb:1-2 transport_id:1\n"` → state `unauthorized`, product/model boş; boş yük `0000` → boş liste.
  - `AdbClient.ReverseAddSendsTransportThenForward`: fake istekleri tam olarak `["host:transport:HA2A6G5W","reverse:forward:tcp:27183;tcp:27183"]`; yanıt `OKAY`,`OKAY` (+ ikinci senaryoda `OKAY`,`OKAY0000`) → ok.
  - `AdbClient.ReverseAddTransportFail`: `FAIL…device 'X' not found` → hata mesajı taşınır.
  - `AdbClient.ReverseRemoveAllRequest`: ikinci istek `"reverse:killforward-all"`.
  - `AdbClient.ShellReadsUntilEof`: `"shell:echo hi"` → fake `OKAY` + `hi\n` + kapat → `"hi\n"`.
  - `AdbClient.DropMidReplyDoesNotHang`: `drop_after_bytes(6)` → `!ok` ≤ `io_timeout_ms`'in 2 katı içinde.
  - `AdbClient.EnsureServerSpawnsOnce`: `adb_path` = testin yazdığı betik (işaret dosyası oluşturur, çıkar); sunucu yok → betik **tam 1 kez** çalışır, sonuç hata (`server unreachable after start-server`); sunucu varken (fake) betik hiç çalışmaz.
  - `AdbClient.TrackDevicesDeliversUpdates`: fake iki güncelleme (`0000`, bir cihaz) gönderip kapatır → callback 2 kez (boş, 1 cihaz); `stop=true` → ≤ 200 ms'de döner.
- [ ] **Step 3: Çalıştır, FAIL doğrula** — `cd host && cmake --preset debug && cmake --build --preset debug && ctest --preset debug -R 'Adb'` → derleme/test FAIL.
- [ ] **Step 4: Uygula.** `connect_tcp` + `poll` zaman aşımlı `read_exact`; `SIGPIPE` için `MSG_NOSIGNAL`. `devices-l` ayrıştırma: boşlukla böl, ilk iki alan serial/state, kalanlar `key:value`. Her çağrı yeni bağlantı (track hariç).
- [ ] **Step 5: Testler PASS** — aynı komut; ayrıca tüm birim testler yeşil (`ctest --preset debug`).
- [ ] **Step 6: Commit** — `git add host/CMakeLists.txt host/src/transport host/tests/unit && git commit -m "feat(transport): add AdbClient with fake adb server tests"` (Co-Authored-By satırı ile).

---

### Task 2: StreamServer

**Files:**
- Create: `host/src/transport/stream_server.{hpp,cpp}`, `host/tests/unit/test_stream_server.cpp`

**Interfaces:**
- Produces:
```cpp
enum class Channel { Video, Control };
size_t video_sndbuf_bytes(const RcConfig&);                       // 2 * p_cap_bytes
class StreamServer {
 public:
  static Result<std::unique_ptr<StreamServer>> create(uint16_t video_port, uint16_t control_port, size_t video_sndbuf);  // port 0 = rastgele
  uint16_t port(Channel) const;
  Result<void> poll_once(int timeout_ms);              // epoll: kabul et; meşgul kanalda kabul+kapat+logla
  std::optional<UniqueFd> take(Channel);               // kabul edilmiş istemciyi teslim alır (kanal "dolu" kalır)
  void release(Channel);                               // kanal yeniden kabul eder
  uint64_t rejected(Channel) const;
  void set_video_sndbuf(size_t);                       // sonraki kabuller için (mod/link değişince)
};
```
- Consumes: `RcConfig` (Task: S07 `make_rc_config`).

- [ ] **Step 1: Başarısız testler:**
  - `VideoSndbuf.TwoPCap`: `video_sndbuf_bytes(make_rc_config(2944,1840,LinkClass::Usb2)) == 196608`; `Usb3 → 512000`.
  - `StreamServer.AcceptsOneClientPerChannel`: bağlan → `poll_once` → `take(Video)` dolu; ikinci bağlantı `poll_once` sonrası peer'de EOF, `rejected(Video)==1`; `release(Video)` sonrası yeni bağlantı kabul edilir.
  - `StreamServer.ClientSocketOptions`: kabul edilen video soketinde `TCP_NODELAY==1`, `SO_SNDBUF >= 196608` ve `<= 4*196608`.
  - `StreamServer.ListenTwiceReportsPort`: aynı sabit portta ikinci `create` → `error().code == EADDRINUSE`, mesaj port numarasını içerir.
  - `StreamServer.ChannelsIndependent`: video doluyken kontrol kabulü etkilenmez.
- [ ] **Step 2: FAIL doğrula** (`ctest --preset debug -R StreamServer`).
- [ ] **Step 3: Uygula.** `SO_REUSEADDR`, `O_NONBLOCK`, epoll; kabul edilen soketler non-blocking + `TCP_NODELAY`; video sokete `SO_SNDBUF` (çekirdek ikiye katlar, test aralığı buna göre).
- [ ] **Step 4: PASS**, tüm birim testler yeşil.
- [ ] **Step 5: Commit** — `feat(transport): add StreamServer with single-client channels`.

---

### Task 3: VideoSender (K-14)

**Files:**
- Create: `host/src/transport/video_sender.{hpp,cpp}`, `host/tests/unit/test_video_sender.cpp`

**Interfaces:**
- Produces:
```cpp
struct VideoSenderStats { uint64_t frames, bytes, rejected_oversize, rejected_busy, rejected_no_client, write_errors; uint32_t write_us_avg, write_us_max; };
struct VideoSenderOptions {
  size_t buffer_bytes = 2u << 20; size_t chunk = 65536;
  std::function<void()> on_idle;                      // kare tamamen yazıldı (sender iş parçacığı) → Session: loop.set_sender_busy(false)
  std::function<void()> on_disconnect;                // EPIPE/ECONNRESET (bir kez)
  std::function<ssize_t(int, const iovec*, int)> writev_fn;   // test enjeksiyonu; varsayılan sendmsg(MSG_NOSIGNAL)
};
class VideoSender {
 public:
  explicit VideoSender(VideoSenderOptions);           // tampon ve iş parçacığı burada hazırlanır
  ~VideoSender();
  void attach(UniqueFd sock); void detach();           // iş parçacığı güvenli
  bool try_submit(const EncodedFrame&, uint64_t t_capture_us, uint32_t seq);   // memcpy → kendi tamponu; asla kesmez
  VideoSenderStats stats() const;
};
```
`try_submit` false: slot meşgul, istemci yok veya `data.size() > buffer_bytes` (sayaç artar). Başlık: tip `MAYA_MSG_VIDEO_AU`, `seq`, `t_capture_us`, bayraklar `KEYFRAME|CODEC_CONFIG` (keyframe), `REFINEMENT` (refinement). Çağıran sözleşmesi (Task 9): `set_sender_busy(true)` **önce**, `try_submit` sonra; başarısızsa `request_idr` (referans zinciri bozuldu).

- [ ] **Step 1: Başarısız testler** (`socketpair` + `StreamReassembler` ile alıcı):
  - `VideoSender.ChunksNeverExceed64K`: `writev_fn` sarmalayıcısı çağrı başına toplam iov boyutunu kaydeder; 300 000 baytlık kare → her çağrı ≤ 65536, alıcıda yeniden birleşen mesaj bayt bayt eşit, `seq`/`t_capture_us` doğru.
  - `VideoSender.PartialWriteContinues`: `writev_fn` her çağrıda en çok 1000 bayt kabul eder, sonra `EAGAIN` verir → kare yine eksiksiz teslim edilir (EPOLLOUT ile).
  - `VideoSender.BusyThenIdleSignal`: alıcı okumayana kadar `try_submit` ikinci kez false (`rejected_busy==1`), `on_idle` henüz çağrılmadı; alıcı okuyunca `on_idle` tam 1 kez, sonra `try_submit` true.
  - `VideoSender.OversizeRejectedNeverTruncated`: tam `2<<20` bayt kabul (true); `(2<<20)+1` → false, `rejected_oversize==1`, soketten hiçbir bayt gitmez.
  - `VideoSender.CopiesFrame`: `try_submit` döndükten sonra kaynak tampon `0xAA` ile ezilir → alıcı özgün baytları alır.
  - `VideoSender.NoClientRejects`: `attach` yok → false, `rejected_no_client==1`.
  - `VideoSender.PeerCloseMidFrameNoSigpipe`: kare yazılırken peer kapanır → süreç ölmez, `on_disconnect` tam 1 kez, `write_errors==1`, sonraki `try_submit` false.
  - `VideoSender.StatsCounters`: 3 kare sonrası `frames==3`, `bytes` = toplam yük+3·24, `write_us_max >= write_us_avg`.
- [ ] **Step 2: FAIL doğrula.**
- [ ] **Step 3: Uygula.** Tampon = `[24 B başlık | 2 MiB]` ctor'da ayrılır; tek sender iş parçacığı `eventfd`+epoll (kare var / `EPOLLOUT`); `iovec` offset ilerletme; yazma süresi `now_us()` farkı. Yazma bitince slotu boşalt **sonra** `on_idle`.
- [ ] **Step 4: PASS** + tüm birim yeşil, ASan/UBSan: `cmake --preset debug` zaten sanitizer'lı.
- [ ] **Step 5: Commit** — `feat(transport): add VideoSender with single-frame queue and 64K chunking`.

---

### Task 4: Saat senkronu + FrameMetaRing + CSV istatistik

**Files:**
- Create: `host/src/control/clock_sync.{hpp,cpp}`, `host/src/control/stats_csv.{hpp,cpp}`, `host/tests/unit/test_clock_sync.cpp`, `host/tests/unit/test_stats_csv.cpp`
- Modify: `protocol/PROTOCOL.md` (STATS anlamı bölümü)

**Interfaces:**
- Produces:
```cpp
struct SyncSample { int64_t offset_us, rtt_us; };                 // offset = client - host
SyncSample ntp_sample(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3);   // int64 farklar
class ClockSync {                                                  // son 8 örnek, en düşük RTT kazanır (eşitlikte yenisi)
 public: bool add(SyncSample);   // rtt < 0 veya rtt > 1 s → reddet (false)
  bool valid() const; int64_t offset_us() const; int64_t best_rtt_us() const;
  uint64_t client_to_host(uint64_t t_client) const;
};
class PingSchedule {                                               // ilk 8 PING 20 ms arayla, sonra 2 s
 public: explicit PingSchedule(uint64_t start_us); bool due(uint64_t now_us) const; void sent(uint64_t now_us); uint32_t count() const;
};
struct FrameMeta { uint32_t seq; uint64_t t_capture_us; uint32_t bytes; uint8_t qp; char kind; };  // 'I','P','R'
class FrameMetaRing { public: void put(const FrameMeta&); std::optional<FrameMeta> get(uint32_t seq) const; };  // 512 yuva, mutex
struct CsvRow { uint32_t seq; uint64_t t_capture, t_recv, t_decoded, t_swap; int64_t latency_us; uint32_t bytes; uint8_t qp; char kind; };
std::string csv_header();                                          // "seq,t_capture_us,t_recv_us,t_decoded_us,t_swap_us,latency_us,bytes,qp,kind"
std::string format_csv_row(const CsvRow&);
std::vector<CsvRow> rows_from_stats(const MayaStats&, const ClockSync&, const FrameMetaRing&, uint32_t& last_seq, uint64_t& unmatched);
class StatsCsvWriter {
 public: static Result<std::unique_ptr<StatsCsvWriter>> create(const std::string& dir, uint64_t wall_time_s);  // stats-YYYYmmdd-HHMMSS.csv, dizini mkdir -p
  void push(const CsvRow&);          // sınırlı kuyruk (8192), dolarsa `dropped()` artar; kilit kısa, I/O yok
  uint64_t dropped() const; std::string path() const; void close();   // iş parçacığı 1 s'de bir yazar+flush
};
```

- [ ] **Step 1: Başarısız testler** (`test_clock_sync.cpp`):
  - `NtpSample.FixedCase1`: `ntp_sample(1000,5000,5010,1030) == {offset 3990, rtt 20}`.
  - `NtpSample.FixedCase2NegativeOffset`: `(10'000'000, 8'000'500, 8'000'700, 10'001'200) == {-2'000'000, 1000}`.
  - `ClockSync.PicksLowestRttOfLast8`: örnek RTT'leri `{900,100,500}` → `offset` = 100'lüğün offset'i; sonra 8 yeni yüksek-RTT örnek → eski en iyi pencereden çıkar, yeni en düşük seçilir.
  - `ClockSync.RejectsOutliers`: `rtt=-5` ve `rtt=2'000'000` → `add()==false`, `valid()==false` (hiç örnek yoksa); `client_to_host(x)` valid değilken `0` döner ve çağıranlar `valid()` kontrol eder.
  - `PingSchedule.BurstThenSteady`: `start=0`: `due(0)`; `sent(0)`; `!due(19999)`, `due(20000)`; 8 gönderim sonrası bir sonraki due = son gönderim + 2'000'000.
  - `test_stats_csv.cpp`: `FrameMetaRing.EvictsOldSeq` (seq 1 ve 513 aynı yuva → `get(1)` boş); `CsvRow.FormatExact`: `{7,1000,1500,1800,2100,1100,4096,24,'P'}` → `"7,1000,1500,1800,2100,1100,4096,24,P"`; `RowsFromStats.ConvertsAndDedupes`: offset=+2'000'000 (client önde), örnek `t_swap_client=2'003'000`, `t_capture=1'000` → `t_swap_host=3'000`, `latency_us==2000`; aynı pencere ikinci STATS'ta tekrar gelirse satır üretilmez (`last_seq` ile); `RowsFromStats.SkipsWhenClockInvalidOrNoSwap`: `valid()==false` veya `t_swap==0` → satır yok; meta evicted → `unmatched` artar; `n_samples=200` verilen ham yapıda en çok 32 örnek işlenir.
  - `StatsCsvWriter.CreatesNamedFileWithHeader`: temp dizin (yok), `wall_time_s` sabit → dosya adı `stats-20261203-101500.csv` (TZ=UTC varsayımı için `gmtime` yerine yerel zaman kullanılırsa testte `TZ=UTC` ayarla), ilk satır başlık; 10 000 `push` sonrası `close()` → 10 000 satır; kuyruk 8192'yi aşan hızlı push'ta `dropped()` sayar, `push` 50 µs'yi geçmez (ölçüm yalnızca loglanır, assert yok).
- [ ] **Step 2: FAIL doğrula.**
- [ ] **Step 3: Uygula.** `rows_from_stats`: önce `n_samples` kırp; yalnızca `seq > last_seq` (sarmayı `int32_t` farkıyla ele al); `t_*_host = client_to_host(...)`; `latency = t_swap_host - t_capture` (int64). Writer: tek iş parçacığı, `fprintf` + `fflush` 1 s'de bir; dosya modu 0600.
- [ ] **Step 4: `PROTOCOL.md` STATS bölümü:** (Türkçe) `frames_recv/decoded/rendered/dropped` **oturum başından kümülatif** sayaçlardır (aralık başına değil); yüzdelikler son 64 örnek üzerinde kayan pencere; `samples[]` son ≤32 kare, **eskiden yeniye**, ardışık STATS'larda **çakışır** → alıcı `seq` ile tekilleştirir; `t_*_us` istemci saatindedir (host'a çevrim `t - offset`). `t_swap_us==0` = henüz gösterilmedi.
- [ ] **Step 5: PASS** + tüm birim yeşil.
- [ ] **Step 6: Commit** — `feat(control): add clock sync, frame meta ring and CSV stats writer`.

---

### Task 5: ControlChannel

**Files:**
- Create: `host/src/control/control_channel.{hpp,cpp}`, `host/tests/unit/test_control_channel.cpp`
- Modify: `host/tools/testrecv/main.cpp` (STATS örneklerinde `t_decoded_us = t_swap_us = t_recv_us`; "testrecv'de çözücü yok" yorumu) — CSV'nin testrecv ile dolması için.

**Interfaces:**
- Produces:
```cpp
struct ControlHandlers {
  std::function<void(const MayaHello&)> on_hello;          // n_* kırpılmış
  std::function<void(uint32_t reason)> on_request_idr;     // kontrol iş parçacığı; Session → FrameLoop::request_idr()
  std::function<void(const MayaStats&)> on_stats;          // n_samples ≤ 32
  std::function<void(uint32_t reason)> on_bye;
  std::function<void()> on_closed;                         // EOF/hata (bir kez)
};
class ControlChannel {
 public:
  ControlChannel(ControlHandlers, std::function<uint64_t()> clock = now_us);   // iş parçacığı start() ile
  void start(UniqueFd sock);  void stop();
  bool send_config(const MayaConfig&);                     // kuyruğa; hiç kaybolmaz
  bool send_bye(uint32_t reason);
  void send_cursor_shape(const MayaCursorShape&, std::span<const uint32_t> argb);
  void send_cursor_pos(const MayaCursorPos&);              // tek yuvalı, en-son-kazanır
  ClockSync& clock_sync();  uint64_t skipped_unknown() const;
};
```
Giden: mutex'li sınırlı kuyruk (256 KiB; dolarsa `CURSOR_SHAPE` düşer ve sayılır, `CONFIG/BYE/PING` asla), `CURSOR_POS` ayrı yuva; yazma non-blocking + `POLLOUT`. PING zamanlaması `PingSchedule`; PONG → `ntp_sample(t0, t1, t2, t3=clock())`.

- [ ] **Step 1: Başarısız testler** (`socketpair`, istemci tarafı `StreamReassembler`):
  - `Control.HelloStoredAndConfigRoundTrip`: istemci HELLO yollar → `on_hello` alanları aynı; `send_config(cfg)` → istemci `read_payload<MayaConfig>` ile eşit (`enc_w=2944, enc_h=1840, link_class=0`).
  - `Control.PingBurstThenPongSetsClock`: `start` sonrası sahte saat ilerletilerek ilk 8 PING 20 ms arayla alınır; istemci PONG döner (offset +5 000 000 simüle) → `clock_sync().valid()` ve `offset_us()` ≈ +5'000'000 ± rtt.
  - `Control.RequestIdrForwarded`: `REQUEST_IDR{reason=3}` → `on_request_idr(3)` tam 1 kez.
  - `Control.UnknownTypeSkipped`: tip `0x55` (payload 100 B) ardından `REQUEST_IDR` → `skipped_unknown()==1` ve IDR işlendi.
  - `Control.ShortHelloGetsByeInternal`: 10 baytlık HELLO → istemci `BYE{INTERNAL}` alır, ardından EOF; `on_closed` 1 kez.
  - `Control.StatsClampedTo32`: `n_samples=200` yazılmış STATS → `on_stats` içinde `n_samples==32`.
  - `Control.ByeForwardedAndClosed`: `BYE{0}` → `on_bye(0)`.
  - `Control.CursorPosLatestWins`: peer okumazken 1000 × `send_cursor_pos(x=i)`; sonra peer okumaya başlar → en çok 3 `CURSOR_POS` gelir, sonuncusu `x==999`; araya `send_config` konan mesaj sırası bozulmadan gelir.
  - `Control.OutboundBoundedNoBlock`: peer okumazken 10 000 `send_cursor_shape(16 KB)` çağrısı toplam < 1 s'de döner (bloklamaz), `CONFIG` ve `BYE` kuyruğa alınır ve sonra teslim edilir.
  - `Control.NoHelloHandshakeIsSessionConcern`: HELLO gelmezse kanal kendiliğinden bir şey yapmaz (zaman aşımı Task 10'da).
- [ ] **Step 2: FAIL doğrula.**
- [ ] **Step 3: Uygula.** Tek iş parçacığı: `poll(sock, wake_eventfd)` + `PingSchedule.due`; her `feed`/`commit` sonrası `next()` boşalana dek çek; `StreamReassembler` kapasitesi `24 + 16 KiB` üstü bilinmeyen tiplerin atlanmasını mevcut sözleşmeye bırakır. Handler'lar kilitsiz çağrılır.
- [ ] **Step 4: testrecv değişikliği** — `fs.t_decoded_us = fs.t_swap_us = t_recv`; `ctest --preset debug -R 'testrecv|roundtrip'` yeşil kalır.
- [ ] **Step 5: PASS** + tüm birim yeşil.
- [ ] **Step 6: Commit** — `feat(control): add ControlChannel with NTP ping, bounded outbound queue`.

---

### Task 6: İmleç — saf matematik + CursorTracker (K-06)

**Files:**
- Create: `host/src/cursor/cursor_math.{hpp,cpp}`, `host/src/cursor/cursor_tracker.{hpp,cpp}`, `host/tests/unit/test_cursor_math.cpp`, `host/tests/hw/test_cursor_hw.cpp`
- Modify: `host/tests/hw/CMakeLists.txt` (yeni dosyayı `maya_hw_tests`'e ekle), `protocol/PROTOCOL.md` (CursorShape: "host XFixes'ten gelen premultiplied pikseli un-premultiply ederek gönderir")

**Interfaces:**
- Produces:
```cpp
struct Point { int32_t x, y; };  struct Size { uint32_t w, h; };
std::optional<Point> map_cursor(int root_x, int root_y, Rect output_rect, Size logical, Size encoded);   // (x-rx)*enc_w/logical_w, int64 tamsayı bölme (sıfıra doğru)
uint32_t unpremultiply_argb(uint32_t p);                       // a=0→0; a=255→p; c=min(255,(c*255+a/2)/a)
uint32_t shape_hash(uint16_t w, uint16_t h, int16_t hot_x, int16_t hot_y, std::span<const uint32_t> px);   // FNV-1a 32, w,h,hot_x,hot_y (LE) sonra pikseller (LE u32)
class MotionCoalescer {                                        // ≤120 Hz (interval 8333 µs)
 public: struct Decision { enum class Act { QueryNow, ArmUntil, Nothing } act; uint64_t at_us; };
  Decision on_motion(uint64_t now_us); Decision on_timer(uint64_t now_us);
};
struct CursorSink { std::function<void(const MayaCursorShape&, std::span<const uint32_t>)> on_shape; std::function<void(const MayaCursorPos&)> on_pos; };
class CursorTracker {
 public: static Result<std::unique_ptr<CursorTracker>> create(CursorSink);   // KENDİ xcb bağlantısı
  Result<void> start(); void stop();
  void set_geometry(Rect output_rect, Size logical, Size encoded);          // iş parçacığı güvenli (mod değişimi)
  void resend();                                                             // yeni istemci: mevcut şekil+konum yeniden
};
```
- [ ] **Step 1: Başarısız testler** (`test_cursor_math.cpp`):
  - `MapCursor.Corners`: `output_rect{1920,0,2944,1840}`, logical=encoded=2944×1840: `(1920,0)→{0,0}`, `(4863,1839)→{2943,1839}`; `(4864,0)`, `(1919,10)`, `(2000,1840)`, `(2000,-1)` → `nullopt`.
  - `MapCursor.FourModes`: logical 1472×920 (2× ölçek), `output_rect{0,0,1472,920}`, `(736,460)` için encoded `2944×1840→{1472,920}`, `2208×1380→{1104,690}`, `1960×1224→{980,612}`, `1472×920→{736,460}`.
  - `MapCursor.NegativeAndOffsetOrigin`: `output_rect{1920,100,…}` ve `root_y=99` → `nullopt`.
  - `Unpremultiply.Cases`: `0x80402010→0x80804020`; `0x00123456→0`; `0xFF112233→0xFF112233`; geçersiz (c>a) `0x10FF0000→0x10FF0000` (255'e kıstırılır).
  - `ShapeHash.Stable`: `shape_hash(1,1,0,0,{0xFF102030}) == 0x22edcf80`, piksel `0xFF102031` → `0x69109b71`, boş görüntü `(0,0,0,0,{}) == 0x9be17165`.
  - `MotionCoalescer.Limits120Hz`: `on_motion(0)→QueryNow`; `on_motion(3000)→ArmUntil@8333`; `on_motion(4000)→Nothing`; `on_timer(8333)→QueryNow`; 1 s boyunca 1000 olay simülasyonunda toplam `QueryNow ≤ 121`.
- [ ] **Step 2: FAIL doğrula**, Step 3: saf fonksiyonları uygula, PASS.
- [ ] **Step 4: `CursorTracker` uygula.** `xcb_xfixes_select_cursor_input(root, DISPLAY_CURSOR)` + açılışta `get_cursor_image`; `xcb_input_xi_select_events` root üzerinde `XI_RawMotion` (`XIAllMasterDevices`); `poll(xcb_fd, timerfd)`; olay → `MotionCoalescer` → `xcb_query_pointer(root)` → `map_cursor`. Görüntü: `unpremultiply_argb` (XFixes pikseli bellekte B,G,R,A = protokol sırası, swizzle yok), `shape_id = shape_hash`, yalnızca değişince `on_shape`; `on_pos` yalnızca `{x,y,visible,shape_id}` değişince. Boşta yalnızca bu olaylar uyandırır (vblank yok). `xcb-xfixes`/`xcb-xinput` için Context7 ile doğrula.
- [ ] **Step 5: hw testi** (`HwCursor.ShapeAndPosFollowXdotool`, sanal çıkış açık, `OutputGuard`): `xdotool mousemove <rx+100> <ry+100>` → ≤ 200 ms'de `on_pos{visible=1, x=100, y=100}` (native mod); çıkış dışına (`mousemove 10 10`) → `visible=0`; ilk `on_shape` geldi ve `w*h*4` bayt, `a=0` pikselin rengi 0; `HwCursor.IdleNoWakeups`: 3 s hareketsizlik → `on_pos` 0 çağrı.
- [ ] **Step 6: Commit** — `feat(cursor): add cursor math, XFixes/XI2 tracker and hw test`.

---

### Task 7: Bağlantı sınıfı + saf Session mantığı

**Files:**
- Create: `host/src/daemon/link_detect.{hpp,cpp}`, `host/src/daemon/session_state.{hpp,cpp}`, `host/src/daemon/cli.{hpp,cpp}`, `host/tests/unit/test_link_detect.cpp`, `host/tests/unit/test_session_state.cpp`, `host/tests/unit/test_cli.cpp`

**Interfaces:**
- Produces:
```cpp
struct LinkInfo { LinkClass link; int speed_mbps; bool known; };
LinkInfo detect_link(const std::string& sysfs_usb_dir, const AdbDevice&);    // 1) <dir>/<dev.usb>/speed  2) */serial==serial → speed  3) bilinmiyor → {Usb2, 0, false}
std::optional<AdbDevice> select_device(const std::vector<AdbDevice>&, std::string* hint);   // ilk state=="device"; unauthorized/offline → hint

enum class SState { WaitDevice, Reverse, WaitClient, Handshake, Streaming, Teardown, Stopped };
enum class SEvent { DeviceReady, ReverseOk, ReverseFailed, ClientsConnected, HelloOk, HelloRejected, HandshakeTimeout, ClientGone, ByeReceived, ModeChanged, TeardownDone, StopRequested };
class SessionFsm { public: explicit SessionFsm(bool no_adb); void on(SEvent); SState state() const; bool stopping() const; };
class IdrRetryGate {                       // R8: yalnızca başarılı kareden sonra veya son izinden ≥100 ms sonra izin
 public: bool allow(uint64_t now_us); void on_success();
};
enum class HelloVerdict { Ok, BadVersion, NoHevc, TooLarge };
HelloVerdict evaluate_hello(const MayaHello&, uint32_t enc_w, uint32_t enc_h);   // fourcc hvc1 + max_w/h >= enc
struct CliOptions { bool foreground, no_adb; std::string config_path, connector; std::optional<LogLevel> log_level; std::optional<LinkClass> link; bool help, version; };
Result<CliOptions> parse_cli(int argc, const char* const* argv);
```
- [ ] **Step 1: Başarısız testler:**
  - `LinkDetect.*` (geçici sahte sysfs dizini): `usb "1-2"` + `speed` `"480\n"` → Usb2/480/known; `"5000"` → Usb3; `"10000"` → Usb3; `"12"` → Usb2; `speed` yok → `{Usb2,0,known=false}`; usb alanı boş ama `*/serial` eşleşirse bulunur.
  - `SelectDevice.*`: `[unauthorized, device]` → ikincisi; yalnız `unauthorized` → `nullopt` ve `hint` "unauthorized" + "Allow USB debugging" içerir; boş liste → `nullopt`, hint "no device".
  - `SessionFsm.Table` (adb modu): `WaitDevice+DeviceReady→Reverse`; `Reverse+ReverseOk→WaitClient`; `Reverse+ReverseFailed→WaitDevice`; `WaitClient+ClientsConnected→Handshake`; `Handshake+HelloOk→Streaming`; `Handshake+HelloRejected|HandshakeTimeout→Teardown`; `Streaming+ClientGone|ByeReceived→Teardown`; `Streaming+ModeChanged→Streaming`; `Teardown+TeardownDone→WaitDevice`; `no_adb=true`: başlangıç `WaitClient`, `TeardownDone→WaitClient`; geçersiz çift durumu değiştirmez; herhangi durum+`StopRequested→Teardown` (`stopping()==true`), sonra `TeardownDone→Stopped`.
  - `IdrRetryGate.Table`: `allow(1'000'000)==true`; hemen `allow(1'050'000)==false`; `allow(1'100'001)==true`; `on_success()` sonrası `allow(1'100'002)==true`; art arda 10 hata (`allow` çağrıları 10 ms arayla, `on_success` yok) → toplam izin ≤ 2/100 ms.
  - `EvaluateHello.*`: sürüm 2 → `BadVersion`; codecs boş → `NoHevc`; `hvc1` max 1920×1080 ve istek 2944×1840 → `TooLarge`; `hvc1` 4096×4096 → `Ok`; `n_codecs=200` (kırpılmadan gelmiş) güvenle ele alınır (kırpılır, çökmez).
  - `Cli.*`: `--foreground --no-adb --connector DP-5 --log-level debug --config /x` → alanlar; `--foreground` yoksa hata ("daemon mode arrives in S11"); bilinmeyen bayrak → hata; `--link usb4` → hata, `--link usb3` → `Usb3`; `--version`/`--help` `foreground` gerektirmez.
- [ ] **Step 2: FAIL**, **Step 3: Uygula**, **Step 4: PASS** (tüm birim yeşil).
- [ ] **Step 5: Commit** — `feat(daemon): add link detection, session FSM, IDR retry gate and CLI parser`.

---

### Task 8: S06/S07 devirleri — FrameLoop ve VirtualOutput

**Files:**
- Modify: `host/src/clock/frame_loop.{hpp,cpp}` (`apply` döngü; `FrameLoopOptions::randr_filter`), `host/src/output/randr.hpp` + `randr_xcb.cpp` (`list_outputs_current`), `host/src/output/virtual_output.{hpp,cpp}` (`event_relevant`, `refresh_mode`), `host/tests/unit/test_virtual_output.cpp`, `host/tests/hw/test_hw.cpp`
- Create: `host/src/output/randr_event_worker.{hpp,cpp}`, `host/tests/unit/test_randr_event_worker.cpp`

**Interfaces:**
- Produces:
```cpp
// IRandr (sanal olmayan varsayılan, mevcut fake'ler bozulmaz):
virtual Result<std::vector<OutputInfo>> list_outputs_current() { return list_outputs(); }   // XcbRandr: GetScreenResourcesCurrent (probe(false)), yeniden tarama yok
// VirtualOutput:
bool event_relevant(const xcb_generic_event_t&) const;      // yalnız output_changed(); X turu yok → yakalama iş parçacığından güvenli
void refresh_mode();                                        // list_outputs_current + mod karşılaştır + callback (worker'dan)
// FrameLoopOptions:
std::function<bool(const xcb_generic_event_t&)> randr_filter;   // false → capture_.invalidate() ve on_randr_event atlanır
class RandrEventWorker {                                    // coalescing tek iş parçacığı
 public: explicit RandrEventWorker(VirtualOutput&); ~RandrEventWorker();
  void post(const xcb_generic_event_t&);                    // O(1), X turu yok; alakasızsa uyandırmaz
};
```
- [ ] **Step 1: Başarısız birim testler:**
  - `VirtualOutputEvents.EventRelevantFiltersWithoutXRoundTrip`: fake `IRandr`: `output_changed` başka çıkış adı → `event_relevant==false`, kendi adı/`"*"` → `true`; fake'in `list_outputs`/`list_outputs_current` çağrı sayaçları 0.
  - `VirtualOutputEvents.RefreshUsesCurrentNotProbe`: `refresh_mode()` → `current_calls==1`, `probe_calls==0`; yeni mod → `set_mode_change_callback` 1 kez; aynı mod tekrar → 0.
  - `RandrEventWorker.PostDoesNotBlock`: fake `list_outputs_current` 200 ms uyur; 5 × `post` toplam < 5 ms (ölçüm: `now_us`), `~RandrEventWorker` bekler ve katılır.
  - `RandrEventWorker.CoalescesBurst`: 50 hızlı alakalı `post` → `refresh` sayısı ≤ 3, son mod callback'e ulaşır; alakasız olaylar `refresh` yaratmaz.
- [ ] **Step 2: FAIL**, **Step 3: Uygula** (`event_relevant` mevcut `on_randr_event` içindeki `output_changed` mantığı; `on_randr_event` geriye uyumluluk için `event_relevant`+`refresh_mode` çağırır; worker `condvar`+bayrak).
- [ ] **Step 4: hw testi (FrameLoop özyinelemesi)** `HwLoop.DeferredCaptureIteratesNotRecurses` (test_hw.cpp): `on_frame` içinde ilk 50 çağrıda `loop->request_idr()`; her çağrıda `__builtin_frame_address(0)` kaydedilir → 50 kare boyunca `max-min == 0` (özyineleme olsaydı yığın derinleşirdi), tüm 50 kare gelir. Önce mevcut kodda FAIL gözlenir.
- [ ] **Step 5: `FrameLoop::apply` döngüye çevir:** `for(;;){ … capture/on_frame …; if (deferred_ && !in_callback_) { a = *deferred_; deferred_.reset(); continue; } return Ok(); }` — özyinelemeli `return apply(d, t_us)` kalkar. `handle_xcb` RandR dalı: `randr_filter` varsa ve false ise `invalidate`/callback atlanır.
- [ ] **Step 6: PASS** birim (`ctest --preset debug`), hw: `sg video -c 'ctest --preset debug-hw -R HwLoop'` (**[KULLANICI]** önce `dev-setcap.sh`, bkz. [KULLANICI] tablosu).
- [ ] **Step 7: Commit** — `fix(clock,output): iterate deferred capture, move RandR handling off the capture thread`.

---

### Task 9: StreamPipeline (kur/yık) + hata kancası (R8)

**Files:**
- Create: `host/src/daemon/stream_pipeline.{hpp,cpp}`, `host/tests/unit/test_error_hook.cpp`, `host/tests/hw/test_session_hw.cpp` (Task 10/11'de genişler)
- Modify: `host/tests/unit/test_encode_pipeline.cpp` (gerekirse fake'leri paylaş), `host/tests/hw/CMakeLists.txt`, `host/tests/hw/hw_common.hpp` (`Activity` sınıfını üç kopyadan buraya taşı; kopyalar silinir)

**Interfaces:**
- Produces:
```cpp
struct StreamEnv { DrmDevice& drm; VirtualOutput& out; VaContext& va; ClockBoostGovernor& gov; xcb_connection_t* req_conn; xcb_connection_t* ev_conn; const Config& cfg; };
struct StreamHooks {
  std::function<void(const EncodedFrame&, const FrameRecord&)> on_encoded;   // capture thread
  std::function<void(PacerState)> on_state;   // gov.on_state_change zaten içeride bağlanır
  std::function<void(const xcb_generic_event_t&)> on_randr;                   // RandrEventWorker.post'a gider
};
class StreamPipeline {
 public:
  static Result<std::unique_ptr<StreamPipeline>> build(StreamEnv&, const Mode&, LinkClass, StreamHooks);   // resolve KMS path + capture + converter + encoder + pipeline + loop (start edilmez)
  Result<void> start(); void stop();                 // stop: loop.stop() önce
  FrameLoop& loop(); EncodePipeline& pipeline(); const RcConfig& rc() const; uint32_t enc_w() const, enc_h() const;
  ~StreamPipeline();                                 // sıra: loop → cache.set_on_evict({}) → pipeline → conv → enc → capture
};
std::function<void()> make_error_hook(IdrRetryGate&, std::function<uint64_t()> clock, std::function<void()> request_idr);
```
`build` her çağrıda `DrmDevice::resolve(connector)` ile KMS yolunu **yeniden çözer** (S06 devri: her `enable()` sonrası), `output_rect` RandR'dan hesaplanır, `FrameLoopOptions.randr_filter = out.event_relevant`.

- [ ] **Step 1: Başarısız testler** (`test_error_hook.cpp`, fake converter/encoder ile `EncodePipeline`):
  - `ErrorHook.RequestsIdrOncePerFailureBurst`: converter her karede hata verir; saat 10 ms adımlı → 10 hata boyunca `request_idr` ≤ 1 (100 ms içinde); 150 ms sonra yeniden 1.
  - `ErrorHook.SuccessReArms`: hata → izin; başarılı kare (`gate.on_success()` çağrısı `on_encoded` sarmalayıcısından) → bir sonraki hata hemen izin alır.
  - `ErrorHook.NeverRecursesIntoPipeline`: kanca içinden `request_idr` çağrısı pipeline'ı yeniden çağırmaz (sayaç 1).
- [ ] **Step 2: FAIL**, Step 3: `make_error_hook` + `build/start/stop` uygula; `on_encoded` sarmalayıcısı `gate.on_success()` çağırır. Pipeline kancası: `pipeline.set_on_error(make_error_hook(...))`.
- [ ] **Step 4: hw testleri** (`test_session_hw.cpp`):
  - `HwStream.BuildDestroyCyclesNoLeak`: `enable` → `build/start/stop/destroy` × 3 (her seferinde `disable`+`enable`, ikincide mod 1472×920'ye değişir) → `count_fds()` döngü başı = sonu, sanal çıkış sonunda kapalı, `build` her seferinde başarılı (KMS yolu yeniden çözüldü).
  - `HwStream.TearFreeOnAfterEnable`: `enable()` sonrası `StreamPipeline` kurulmadan `out.set_tearfree(true)` (Session sorumluluğu, burada yardımcı) → xrandr `TearFree: on`; scanout FB tek düzlem (`capture` ilk karede ENOTSUP vermez).
- [ ] **Step 5: PASS** (birim + `HwStream`), **Step 6: Commit** — `feat(daemon): add StreamPipeline lifecycle and retry-limited error hook`.

---

### Task 10: Session + `main.cpp`

**Files:**
- Create: `host/src/daemon/session.{hpp,cpp}`
- Modify: `host/src/daemon/main.cpp`, `host/scripts/dev-setcap.sh` (varsayılan listeye `maya-hostd`), `host/tests/hw/test_session_hw.cpp`

**Interfaces:**
- Consumes: Task 1–9 tamamı.
- Produces:
```cpp
struct SessionOptions { Config cfg; bool no_adb; std::optional<LinkClass> link_override; };
class Session {
 public: Session(SessionOptions);
  int run(const std::atomic<bool>& stop);          // 0 temiz, 1 çalışma hatası; stop→BYE→temiz kapanış
};
```
Akış (SessionFsm ile): ① `AdbClient::ensure_server` + cihaz bekleme (`devices()` 1 s'de bir, `select_device`; ipucu yalnızca değişince loglanır); `detect_link` + USB 2'de uyarı logu. ② `reverse_add` video+kontrol (sonra `reverse_list` ile doğrula, log). ③ `StreamServer.poll_once` ile iki kanal; ilk bağlantıdan sonra diğeri için 5 s, sonra HELLO için 5 s (`HandshakeTimeout`). ④ `evaluate_hello` → `BYE(VERSION)`/`BYE(INTERNAL)`. ⑤ `enable()` + `set_tearfree(true)` + mod → `StreamPipeline::build` → `send_config` → `start` (ilk kare `force_idr`). ⑥ `on_encoded`: `seq++`, `FrameMetaRing.put`, **`loop.set_sender_busy(true)` sonra `VideoSender::try_submit`**; false ise `loop.set_sender_busy(false)` + `gate`'li `request_idr`. `sender.on_idle → loop.set_sender_busy(false)`. `ControlChannel.on_request_idr → loop.request_idr()`. `ControlChannel.on_stats → rows_from_stats → StatsCsvWriter`. ⑦ Mod değişimi (`RandrEventWorker` → `ModeChanged` olayı): `stream.stop()`+yık, yeniden kur (converter+pipeline, `encoder.configure`), `CONFIG` + IDR. ⑧ Teardown: `stream.stop()` (disable'dan **önce**), `send_bye`, `disable()`, `reverse_remove_all`, `StreamServer.release`, `CursorTracker.stop`. `ClockBoostGovernor` oturum başında `on_state_change(Active)` ile (eager acquire). İş parçacıkları: X olay (RandrEventWorker + CursorTracker), capture+encode (loop), sender, control, stats writer. Çıkışta `summary` log satırı: `frames bytes avg_write_us max_write_us rejected clock_offset_us csv_path`.

- [ ] **Step 1: `main.cpp`:** `parse_cli` → `--version/--help` mevcut davranış, `--foreground` gerekli (aksi 2); `SIGINT/SIGTERM` → atomik bayrak + eventfd uyandırma; `SIGPIPE` yok sayılır; çıkış 0/1/2. Başarısız test önce (`test_cli.cpp` Task 7'de bitti; burada `--help` çıktısı güncelleme testi `Cli.HelpMentionsNoAdb`).
- [ ] **Step 2: hw testleri** (`test_session_hw.cpp`, süreç-içi `Session` + test içi sahte tablet: `connect_tcp` + HELLO + `StreamReassembler`):
  - `HwSession.HandshakeConfigIdrStream`: `no_adb`, HELLO (hvc1 4096×4096) → CONFIG (`enc_w=2944,enc_h=1840,link_class=0,color_range=1`) → ilk VIDEO_AU `KEYFRAME|CODEC_CONFIG`, `seq` 0'dan sürekli 100 kare (scroll aktivitesi).
  - `HwSession.BadVersionGetsByeVersion`: HELLO `proto_version=2` → `BYE{VERSION}`, çıkış hâlâ kapalı.
  - `HwSession.NoHelloTimesOutAndRecovers`: bağlan, HELLO gönderme → 5 s sonra bağlantı kapanır; yeni istemci kabul edilir.
  - `HwSession.ClientDropReturnsToWait`: akış sırasında soketler kapatılır → ≤ 2 s'de sanal çıkış KAPALI, yeni istemci akışı yeniden başlatır (`fd` sayısı eşit, 2 döngü).
  - `HwSession.RequestIdrProducesKeyframe`: `REQUEST_IDR{3}` → ≤ 200 ms içinde `KEYFRAME` bayraklı AU.
  - `HwSession.StopSignalSendsBye`: `stop=true` → istemci `BYE{NORMAL}` alır, `run()` 0 döner, çıkış kapalı.
- [ ] **Step 3: Uygula**, **Step 4: PASS** (`HwSession`, `--preset relwithdebinfo-hw`'de de bir kez), tüm birim yeşil.
- [ ] **Step 5: Commit** — `feat(daemon): wire Session and maya-hostd CLI`.

---

### Task 11: hw testleri — 10 dk yerel akış, geri basınç, K-14 yolu

**Files:**
- Create: `host/tests/hw/hostd_local_10min.cpp`, `host/tests/hw/backpressure.cpp`, `host/tests/hw/test_k14_hw.cpp`
- Modify: `host/tests/hw/CMakeLists.txt` (hedefler `maya_hostd_local_10min`, `maya_backpressure`; `add_test(... LABELS hw TIMEOUT 900/300 RESOURCE_LOCK virtual_output)`; `MAYA_HOSTD_PATH`, `MAYA_TESTRECV_PATH` tanımları), `host/tools/testrecv/main.cpp` (`--rcvbuf BYTES`: bağlanmadan önce `SO_RCVBUF`; `--lat-csv FILE`: her AU için `seq,t_recv_us,latency_us`), `host/scripts/dev-setcap.sh` (yeni ikililer)

- [ ] **Step 1: testrecv bayrakları** — `testrecv --help` kullanımına eklenir; birim/entegrasyon: `roundtrip.sh` bozulmaz (`ctest --preset debug -R roundtrip`). Not: mevcut `--throttle-bps` **bayt/s** gibi davranır (jeton kovası bayt düşürür); testler bu birimle yazılır, `PROTOCOL.md`/yardım metnine "bytes per second" notu düşülür.
- [ ] **Step 2: `HostdLocal10Min`** (`MAYA_SOAK_S` varsayılan 600; kısa koşu için 60): `maya-hostd --foreground --no-adb` + `maya-testrecv --out /dev/null --lat-csv … --rcvbuf 262144` alt süreçleri (`fork/exec`), 30 s açık / 30 s kapalı `Activity scroll` döngüsü (boşta→aktif geçişleri dahil). Her 10 s'de `/proc/<hostd>/fd` sayısı ve `VmRSS`. Assert (assertion değerleri):
  - testrecv çıkış kodu 0, `seq_gaps=0`, `frames > 1000`;
  - `lat-csv` p99 `< 30'000 µs`; p50 raporlanır;
  - ilk 60 s sonrası fd sayısı `max-min ≤ 2`; `VmRSS(son) - VmRSS(60. s) ≤ 8 MiB`;
  - hostd `SIGTERM` → testrecv `bye=1`, hostd çıkış 0, `/sys/class/drm/<card>-DP-5/status == off`;
  - CSV `stats-*.csv` var, ≥ 1000 satır, `latency_us` negatif değil, satır `seq`'leri artan.
- [ ] **Step 3: `Backpressure`** (30 s `Activity scroll` × 3 segment, her segmentte yeni hostd+testrecv): A throttle yok; B `--throttle-bps 5000000 --rcvbuf 65536`; C `--throttle-bps 1000000 --rcvbuf 65536`. Assert:
  - her segmentte `seq_gaps=0`, testrecv 0, hostd özet `rejected=0` (kodlanmış kare atılmadı), `write_errors=0`;
  - B: testrecv `latency p99 < 50'000 µs` ve B/A fps oranı ≥ 0.8;
  - C: hostd `frames` < 0.9 × A (fps düştü) **ve** `lat-csv` son üçte birin p99'u ≤ 1.5 × ilk üçte birin p99'u + 10 ms (gecikme büyümüyor);
  - her segment sonunda `/proc` fd sayısı sabit.
- [ ] **Step 4: `HwK14.*`** (`test_k14_hw.cpp`, süreç-içi `StreamPipeline`; sender yerine "tıkalı" sahte: `set_sender_busy(true)` elle verilir, `Activity scroll`):
  - `HwK14.BusyStopsCaptureWhileFbChangesContinue`: busy iken 2 s'de `LoopStats.frames_captured` artmaz, `fb_changes` ≥ 60 artar; `set_sender_busy(false)` sonrası **tam 1** yakalama (catch-up) görülür.
  - `HwK14.IdrRequestYieldsKeyframe`: `request_idr()` → bir sonraki `on_encoded` `keyframe==true`.
  - `HwK14.RefinementAfterScrollStops`: aktivite durur → ≤ 600 ms'de ≥ 1 `refinement==true` kare.
  - `HwK14.NoEncodedFrameDropped`: koşu boyunca `PipelineStats.frames == on_encoded çağrı sayısı`.
- [ ] **Step 5: Çalıştır** — **[KULLANICI]** setcap + (reboot sonrası) `edid_firmware` hazır olmalı ([KULLANICI] tablosu). `cd host && cmake --build --preset relwithdebinfo && sg video -c 'ctest --preset relwithdebinfo-hw --output-on-failure -R "HwK14|Backpressure|HostdLocal"'` — Expected: hepsi PASS; çıktılar `docs/olcumler/ekler/s08/` altına kaydedilir.
- [ ] **Step 6: Commit** — `test(hw): add 10 min hostd soak, backpressure and K-14 path tests`.

---

### Task 12: Gerçek tablet adımı + ölçüm belgesi + kapanış

**Files:**
- Create: `docs/olcumler/S08-tasima-kontrol.md`, `docs/olcumler/ekler/s08/*` (ham loglar)
- Modify: `sessions/ilerleme.md` (S08 ✅ kaydı, durum tablosu, Kalıcı Bilgiler: "Host taşıma/oturum API'si (S08)"), `karar.md` §13 (yalnız karar değiştiyse), `CLAUDE.md` "Mevcut durum" (sıradaki S10), `protocol/PROTOCOL.md` (gerekirse küçük düzeltmeler)

S09 uygulaması hazır (`dev.mayamirror.client`): "gerçek tablet" adımı uygulama ile yapılır; `nc` denemesi yedek.

- [ ] **Step 1: Ön kontrol** — **[KULLANICI]** tablet bağlı, ekran açık/kilitsiz, USB hata ayıklama izinli, uygulama kurulu (`cd android && ./gradlew installDebug`). `~/Android/Sdk/platform-tools/adb devices -l` → `device`.
- [ ] **Step 2:** `host/build/relwithdebinfo/maya-hostd --foreground --connector DP-5 --log-level info` başlat. Beklenen log: cihaz serial, `link=usb2 speed=480`, USB 2 uyarısı, `reverse ok`. Ayrı terminalde `~/Android/Sdk/platform-tools/adb reverse --list` → **iki giriş** (`tcp:27183 tcp:27183`, `tcp:27184 tcp:27184`). Çıktı ekler dizinine kaydedilir.
- [ ] **Step 3: Uygulama ile akış** — tablette uygulamayı aç → hostd logunda `HELLO`, `CONFIG`, ilk IDR; ≥ 60 s akış; tablet STATS'ından `stats-*.csv` satırları (latency_us, offset); `render_us p95` ve CSV `latency_us p50/p95/p99` ölçüme yazılır. (Uygulama yoksa yedek: `adb shell "toybox nc 127.0.0.1 27184"` bağlantı kabulü hostd logunda görülür.)
- [ ] **Step 4: Temizlik** — `Ctrl-C` → hostd çıkışı; `adb reverse --list` **boş**, `xrandr` DP-5 kapalı, sysfs `status` `off`. Çıktıyı ekle.
- [ ] **Step 5: Belge** — `S08-tasima-kontrol.md`: tarih, donanım, komutlar, ham sayılar (Task 11 sonuçları dahil: p50/p99, fps A/B/C, fd/RSS tablosu), sınırlamalar. `ilerleme.md` S08 kaydı (Yapılanlar/Kanıt/Kararlar/Açık sorunlar/Sonraki oturum notları; S10'a aktarılanlar: gerçek tablet latency/KPI, `killforward-all` diğer reverse'leri de siler → S11'de seçici kaldırma).
- [ ] **Step 6: Doğrulama** — `superpowers:verification-before-completion`: `ctest --preset debug`, `ctest --preset release`, hw paketi, `git status` temiz. Commit — `docs(s08): record transport session and hardware measurements`.

---

## [KULLANICI] Adımları (toplu tablo)

| # | Ne zaman | Komut | Geri alma |
|---|---|---|---|
| U1 | Plan onayı (spec [1]) | Planı oku, onayla | — |
| U2 | Her derlemeden sonra hw ikilileri için (Task 8, 9, 10, 11) | `host/scripts/dev-setcap.sh host/build/relwithdebinfo/tests/hw host/build/relwithdebinfo/maya-hostd` (betik komutu gösterip onay ister) | `sudo setcap -r <dosya>` veya build dizinini sil |
| U3 | Her reboot sonrası, hw testlerinden önce | `echo 'DP-5:edid/maya-ideatabpro.bin' \| sudo tee /sys/module/drm/parameters/edid_firmware` | Reboot (kendiliğinden sıfırlanır) |
| U4 | Zamanlama koşuları (Task 11) | Durağan masaüstü: Claude CLI terminalini ayrı bir sanal masaüstüne al / göstergeyi kapat; 10 dk boyunca fare/klavye kullanma | — |
| U5 | Task 12 | Tableti USB'ye tak, ekranı aç, hata ayıklamaya izin ver, `cd android && ./gradlew installDebug` | `adb uninstall dev.mayamirror.client` |
| U6 | Takılı kalırsa (Ctrl-C/ASan abort) | `xrandr --output DisplayPort-4 --off; echo off \| sudo tee /sys/class/drm/card*-DP-5/status`; `~/Android/Sdk/platform-tools/adb reverse --remove-all` | — |

---

## Self-Review

**Spec kapsamı:** [2] AdbClient (T1) · [3] StreamServer (T2) · [4] VideoSender (T3) · [5] ControlChannel/NTP/CSV (T4, T5) · [6] CursorTracker/`map_cursor` (T6) · [7] Session/CLI/link sınıfı (T7, T9, T10) · [8] unit + 10 dk + geri basınç + gerçek tablet (T11, T12). Devirler: S06 (RandR worker, `GetScreenResourcesCurrent`, KMS yeniden çözme, loop-stop-before-disable, TearFree, ilgisiz olayda invalidate yok, K-14 hw testi, un-premultiply) → T8, T9, T10, T6, T11; S07 (R8 kancası + retry sınırı, iteratif deferred, memcpy+2 MiB reddi, yalnız `request_idr`, kapatma sırası, mod değişimi yeniden kurma, governor Active) → T3, T8, T9, T10; S09 (STATS kümülatif belgesi, uygulamayla tablet adımı) → T4, T12. Çıkış ölçütleri: CSV (T4, T11), `adb reverse --list` (T12), sızıntı (T9, T11).

**Adım taraması:** Her adımda imza + test adı + beklenen değer var. Gövdeler yalnızca özgün algoritmalarda (adb yanıtı toleransı, FSM tablosu, apply döngüsü) tarif edildi.

**Tip tutarlılığı:** `IdrRetryGate` (T7) → `make_error_hook` (T9) → Session (T10); `ClockSync/FrameMetaRing/rows_from_stats` (T4) → ControlChannel `clock_sync()` (T5) → Session (T10); `VideoSenderOptions.on_idle` (T3) → `set_sender_busy(false)` (T10); `StreamEnv/Hooks` (T9) ↔ `RandrEventWorker::post` (T8).

**Orantı:** Plan kodun çok altında; gövde yok, yalnızca imza/test/değer.

**Açık varsayımlar (uygulayıcı doğrular):** (a) `reverse:forward` sonrası ikinci yanıtın biçimi gerçek adb ile T12 Step 2'de gözlenir, istemci iki biçimi de kabul eder; (b) `--throttle-bps` bayt/s birimi T11 Step 1'de doğrulanır; (c) XI2 `XIAllMasterDevices` raw motion masaüstü başına olay hızı T6 hw testinde ölçülür.
