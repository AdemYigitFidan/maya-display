# S05 — Protokol (maya-proto v1) + Host İskeleti + Test Araçları: Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans. Steps use checkbox (`- [ ]`) syntax. Subagents: `model: sonnet`, `effort: medium`. Bu plan sonraki tüm oturumların KONTRATIDIR: isimler, imzalar ve tel düzeni değiştirilmez.

**Hedef:** Host ↔ tablet protokolünü tek paylaşılan başlıkta tanımlamak ve TDD ile test etmek. Host C++ iskeletini (derleme, test, ortak altyapı) kurmak. Gerçek encoder ve tablet olmadan uçtan uca protokolü sınayan `maya-testsend` ve `maya-testrecv` araçlarını yazmak.

**Mimari:** `protocol/` header-only, hem host (GCC 13, C++20) hem NDK (clang, C++20) tarafından kullanılır. `host/` CMake + Ninja. `maya_core` static kütüphane, `maya-hostd` (şimdilik yalnızca `--version`/`--help`), `maya_tests` (GoogleTest), iki araç.

**Teknoloji:** C11/C++20, CMake 3.28, Ninja 1.11, GCC 13.3, GoogleTest 1.14 (`find_package(GTest)`), clang-format 18, pkg-config.

**Spec:** `/karar.md` K-11, K-13, K-14, K-22. `/sessions/planlama.md` §3. `/sessions/S05-protokol-ve-host-iskeleti.txt`.

## Global Kısıtlar
- Tip ve bayrak değerleri planlama.md §3.3'ten **aynen**:
  - `HELLO=0x01`, `CONFIG=0x02`, `VIDEO_AU=0x10`, `CURSOR_SHAPE=0x20`, `CURSOR_POS=0x21`, `PING=0x30`, `PONG=0x31`, `REQUEST_IDR=0x40`, `STATS=0x41`, `BYE=0x7F`
  - `KEYFRAME=1u<<0`, `CODEC_CONFIG=1u<<1`, `REFINEMENT=1u<<2`
  - Portlar 27183/27184. `MAYA_PROTO_VERSION=1`. `MAYA_MAX_PAYLOAD=0xFFFFFF`.
- **Tel düzeni = struct bellek düzeni.** Little-endian; her alan doğal hizada; padding açık alan olarak yazılır (`pad`/`reserved`); her struct için `sizeof` ve kritik `offsetof` static_assert'leri bulunur. Hem host (x86-64) hem tablet (arm64) little-endian. `maya_proto_codec.hpp` içinde `static_assert(std::endian::native == std::endian::little)`.
- `maya_proto.h` yalnızca `<stdint.h>`, `<stddef.h>` kullanır, C11 ve C++20 olarak derlenebilir. Codec yalnızca `<array>`, `<span>`, `<cstring>`, `<cstdint>`, `<bit>`, `<type_traits>` kullanır. Platform başlığı yok.
- **Sıcak yol** (header codec, `StreamReassembler`) tahsissiz ve istisnasızdır. Testte global `operator new` sayacıyla doğrulanır.
- Derleme bayrakları: `-Wall -Wextra -Werror -Wconversion -Wsign-conversion`. Debug preset ASan + UBSan.
- DRM, VA, X ve udev kodu yazılmaz, yalnızca pkg-config ile **bulunurlar**. FFmpeg/GStreamer yok.
- Kod ve yorumlar İngilizce. Commit'ler görev başına, conventional + `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- Renk varsayılanı full range (K-07). Referans bağlantı USB 2.0 (K-10). Bu oturumda yalnızca CONFIG'in `color_range` alanını etkiler.

## İnceleme Odağı
1. **Akış ortasında bağlantı kopması** (kısmi başlık veya kısmi payload). Reassembler kısmi veriyi tutar ve çökmeden `next()=false` döner; araçlar temiz kapanır. Test: `Reassembler.PartialThenEof`, testrecv'nin erken EOF testi.
2. **Scratch'ten büyük meşru mesaj** (2 MB IDR, küçük scratch). `ScratchTooSmall` hatası verilir, taşma olmaz. Test: `Reassembler.ScratchTooSmall`.
3. **Bilinmeyen tip arka arkaya** (gelecek sürüm). Atlanır, sonraki bilinen mesaj doğru gelir. Test: `Reassembler.SkipsUnknownTypes`.
4. **Config dosyası yok veya izin hatası.** `load_config` hata kodu ve anlamlı mesaj verir, çökmez. Test: `Config.MissingFile`.
5. **Port meşgul** (önceki testsend hâlâ açık). Araç açık bir hata mesajı ve sıfırdan farklı çıkış kodu verir. Test: entegrasyon betiği özel portlar kullanır (37183/37184).

---

## Dosya Yapısı
```
.clang-format                         (kök)
protocol/
  maya_proto.h                        C11 sabitler + struct'lar
  maya_proto_codec.hpp                C++20 header-only codec + StreamReassembler
  PROTOCOL.md                         tel düzeni, akış, hata davranışı
  CMakeLists.txt                      INTERFACE hedef maya_proto; değişken MAYA_PROTO_TEST_SOURCES
  tests/test_proto.cpp                GoogleTest
  tests/alloc_counter.hpp/.cpp        global operator new sayacı (test yardımcısı)
host/
  CMakeLists.txt  CMakePresets.json
  src/common/{log.hpp,log.cpp,clock.hpp,unique_fd.hpp,result.hpp,config.hpp,config.cpp}
  src/daemon/main.cpp
  tests/unit/{test_config.cpp,test_result.cpp,test_unique_fd.cpp,test_log.cpp,test_annexb.cpp}
  tests/integration/roundtrip.sh
  tests/data/short_1472x920.hevc      (≤ 1 MB; orkestra şefi hazırlar)
  tools/common/sock.hpp/.cpp          araçlara özel TCP yardımcıları
  tools/common/annexb.hpp/.cpp        Annex-B → AU bölme (HEVC)
  tools/testsend/main.cpp  tools/testrecv/main.cpp
```

## Ara Yüz Sözleşmesi (birebir)

### `protocol/maya_proto.h`
- Makrolar:
  - `MAYA_PROTO_VERSION 1u`, `MAYA_PORT_VIDEO 27183u`, `MAYA_PORT_CONTROL 27184u`, `MAYA_HEADER_SIZE 24u`, `MAYA_MAX_PAYLOAD 0xFFFFFFu`
  - `MAYA_FOURCC(a,b,c,d)` (a en düşük bayt). `MAYA_FOURCC_HEVC='hvc1'`, `MAYA_FOURCC_AV1='av01'`, `MAYA_FOURCC_AVC='avc1'`
  - `MAYA_FLAG_KEYFRAME (1u<<0)`, `MAYA_FLAG_CODEC_CONFIG (1u<<1)`, `MAYA_FLAG_REFINEMENT (1u<<2)`
  - `MAYA_CAP_NATIVE60 (1u<<0)`, `MAYA_CAP_LOW_LATENCY (1u<<1)`
  - `MAYA_IDR_REASON_DECODER_ERROR 1`, `_START 2`, `_CONFIG_CHANGE 3`
  - `MAYA_MAX_CODECS 8`, `MAYA_MAX_REFRESH 8`, `MAYA_MAX_FRAME_SAMPLES 32`, `MAYA_DECODER_NAME_LEN 64`
- `enum MayaMsgType`: `MAYA_MSG_HELLO=0x01 … MAYA_MSG_BYE=0x7F` (on tip, §3.3).
- `MAYA_STATIC_ASSERT(cond, msg)`: C'de `_Static_assert`, C++'ta `static_assert`.

| struct | Alanlar (sırayla, LE) | sizeof |
|---|---|---|
| `MayaMsgHeader` | u32 type_len (tip<<24 \| len), u32 seq, u64 t_capture_us, u32 flags, u32 reserved | **24** |
| `MayaCodecCap` | u32 fourcc, u16 max_w, u16 max_h, u32 flags | **12** |
| `MayaHello` | u16 proto_version, u16 android_api, u16 panel_w, u16 panel_h, u16 panel_ppi_x10, u8 n_refresh, u8 n_codecs, u16 refresh_rates_x100[8], MayaCodecCap codecs[8], char decoder_name[64] | **188** |
| `MayaConfig` | u32 session_id, u32 codec_fourcc, u16 enc_w, u16 enc_h, u16 logical_w, u16 logical_h, u8 color_standard (1=BT.709), u8 color_range (0 limited, 1 full), u8 scale_filter_hint (0 auto), u8 link_class (0 usb2, 1 usb3; bilgi) | **20** |
| `MayaCursorShape` | u32 shape_id, u16 w, u16 h, i16 hot_x, i16 hot_y (+ ardından w·h·4 B ARGB8888, premultiplied değil) | **12** |
| `MayaCursorPos` | u32 shape_id, i32 x, i32 y, u8 visible, u8 pad[3] | **16** |
| `MayaPing` | u64 t0_host_us | **8** |
| `MayaPong` | u64 t0_host_us, u64 t1_client_rx_us, u64 t2_client_tx_us | **24** |
| `MayaRequestIdr` | u32 reason | **4** |
| `MayaBye` | u32 reason | **4** |
| `MayaFrameSample` | u32 seq, u32 pad, u64 t_recv_us, u64 t_decoded_us, u64 t_swap_us | **32** |
| `MayaStats` | u32 interval_ms, frames_recv, frames_decoded, frames_rendered, frames_dropped, decode_us_p50, decode_us_p95, render_us_p50, render_us_p95, n_samples (hepsi u32), MayaFrameSample samples[32] | **1064** |

- `MayaConfig.link_class`, S04 kararından gelen tek **ek alandır** (planlama §3.3'te "S05'te tanımlanır" denen payload yapısının parçası). PROTOCOL.md'de belgelenir.

### `protocol/maya_proto_codec.hpp` (`namespace maya::proto`)
```cpp
struct MsgHeaderView { uint8_t type; uint32_t len; uint32_t seq; uint64_t t_capture_us; uint32_t flags; };
struct MessageView  { MsgHeaderView hdr; std::span<const uint8_t> payload; };
enum class ProtoError : uint8_t { None, PayloadTooLarge, ScratchTooSmall, BadHeader };
constexpr bool is_known_type(uint8_t t) noexcept;
constexpr uint32_t pack_type_len(uint8_t type, uint32_t len) noexcept;            // len masked to 24 bits
std::array<uint8_t, 24> encode_header(uint8_t type, uint32_t len, uint32_t seq, uint64_t t_us, uint32_t flags) noexcept;
bool decode_header(std::span<const uint8_t, 24> in, MsgHeaderView& out) noexcept;  // false if type == 0
template <class T> void write_payload(const T& v, std::span<uint8_t> out) noexcept; // requires trivially_copyable, out.size() >= sizeof(T)
template <class T> bool read_payload(std::span<const uint8_t> in, T& v) noexcept;   // false if in.size() < sizeof(T)
class StreamReassembler {
 public:
  explicit StreamReassembler(std::span<uint8_t> scratch, uint32_t max_payload = MAYA_MAX_PAYLOAD) noexcept;
  void feed(std::span<const uint8_t> bytes) noexcept;   // copies; sets ScratchTooSmall if it cannot fit
  std::span<uint8_t> write_area() noexcept;              // zero-copy: compacts, returns free tail for recv()
  void commit(std::size_t n) noexcept;                   // after recv() into write_area()
  bool next(MessageView& out) noexcept;                  // payload valid until next feed/commit/next
  ProtoError error() const noexcept;                     // sticky
  uint64_t skipped_unknown() const noexcept;
  std::size_t buffered() const noexcept;
};
```
- Bilinmeyen tip: payload'ı tümüyle gelince atlanır, sayaç artar, `next` bir sonrakini dener.
- `len > max_payload` → `PayloadTooLarge` (yapışkan, sonrası `next=false`). `24 + len > scratch.size()` → `ScratchTooSmall` (yapışkan).

### `host/src/common` (`namespace maya`)
- `clock.hpp`: `uint64_t now_us() noexcept`, `uint64_t now_ns() noexcept` (`CLOCK_MONOTONIC`).
- `unique_fd.hpp`: `class UniqueFd { explicit UniqueFd(int fd = -1); move-only; int get() const; int release(); void reset(int fd = -1); explicit operator bool() const; ~UniqueFd(); }`.
- `result.hpp`: `struct Error { int code; std::string message; };`, `template <class T> class Result` ve `Result<void>`. Üyeler: `ok()`, `explicit operator bool`, `value()&`/`&&`, `error()`. Fabrikalar: `Ok(T)`, `Ok()`, `Err(int code, std::string msg)` (hepsi `[[nodiscard]]`).
- `log.hpp/.cpp`:
  - `enum class LogLevel { Trace, Debug, Info, Warn, Error }`
  - `void set_log_level(LogLevel)`, `LogLevel log_level()`, `bool parse_log_level(std::string_view, LogLevel&)`
  - `void log_write(LogLevel, const char* module, const char* fmt, ...) __attribute__((format(printf,3,4)))`
  - Makro `MAYA_LOG(level, module, fmt, ...)`: seviye filtresi kontrol edilir, sonra yazılır. Format: `2026-11-20T12:34:56.789 INFO module: msg\n`. thread_local 1024 B buffer, tek `write(2, …)`, tahsis yok, kesilirse `…` eklenir.
  - Test kancası: `void set_log_fd(int fd)`.
- `config.hpp/.cpp`:
  - `struct Config { std::string connector; uint16_t video_port = 27183; uint16_t control_port = 27184; std::string adb_path; LogLevel log_level = LogLevel::Info; bool lock_edp_60hz = false; std::string stats_dir; std::vector<std::string> warnings; };`
  - Varsayılanlar `~` açılmış halde: `adb_path = $HOME/Android/Sdk/platform-tools/adb`, `stats_dir = $HOME/.local/state/maya`.
  - Fonksiyonlar: `Result<Config> parse_config(std::string_view text)`, `Result<Config> load_config(const std::string& path)`, `std::string expand_home(std::string_view)`, `std::string default_config_path()` (`$XDG_CONFIG_HOME` veya `~/.config` + `/maya/hostd.conf`).
  - Kurallar: satır başı/sonu boşluk kırpılır; `#` ile başlayan satır ve ` #` sonrası yorumdur; `key = value`; değer tırnaksız.
  - Bool: true/false/1/0/yes/no. Port 1–65535.
  - Hata kodları: `ConfigError::{FileNotFound=1, ReadError=2, Syntax=3, BadValue=4, MissingRequired=5}`. Mesajda satır numarası yer alır.
  - Bilinmeyen anahtar → `warnings`'e eklenir, hata değildir. `connector` zorunludur.
- `src/daemon/main.cpp`:
  - `maya-hostd --version` → `maya-hostd 0.1.0 (maya-proto 1)`
  - `--help` → kullanım
  - bilinmeyen argüman → çıkış 2
  - argümansız → "not implemented until S08" + çıkış 1
  - Sürüm `project(VERSION 0.1.0)`'dan `MAYA_VERSION` tanımıyla gelir.

### Araçlar
- `tools/common/sock.hpp`:
  - `Result<UniqueFd> listen_tcp(uint16_t port)` (127.0.0.1, SO_REUSEADDR)
  - `Result<UniqueFd> accept_one(int lfd, int timeout_ms)`
  - `Result<UniqueFd> connect_tcp(uint16_t port, int timeout_ms)` (retry 100 ms)
  - `bool set_nodelay(int fd)`, `bool write_all(int fd, std::span<const uint8_t>)`
  - `Result<void> send_msg(int fd, uint8_t type, uint32_t seq, uint64_t t_us, uint32_t flags, std::span<const uint8_t> payload, std::size_t chunk = 65536)`: başlık + payload, ≤ chunk'lık `write` parçaları
- `tools/common/annexb.hpp`:
  - `struct Nal { std::size_t offset; std::size_t size; uint8_t type; };` (offset start code'u içerir)
  - `std::vector<Nal> split_nals_hevc(std::span<const uint8_t>)`
  - `struct AccessUnit { std::size_t offset; std::size_t size; bool irap; bool has_param_sets; };`
  - `std::vector<AccessUnit> split_aus_hevc(std::span<const uint8_t>)`
  - AU kuralları:
    - AU, `first_slice_segment_in_pic_flag=1` olan bir VCL'den (tip 0–31) veya ondan hemen önceki VPS/SPS/PPS/AUD/prefix-SEI (32–35, 39) zincirinden başlar.
    - 36, 37, 38, 40 numaralı NAL'lar mevcut AU'ya aittir.
    - AU'lar dosyayı boşluksuz kaplar (birleştirme = dosya).
- `maya-testsend --file F --size WxH [--fps 60] [--frames N] [--loop] [--video-port P] [--control-port P] [--chunk 65536] [--accept-timeout-ms 10000]`
  - `--size` yoksa dosya adındaki `WxH` kullanılır. SPS ayrıştırma S07'de gelir.
  - Akış: dinle → iki kabul → HELLO bekle (proto_version kontrolü) → CONFIG gönder (HEVC, full range, link_class 0) → AU'ları zamanlayıcıyla gönder. IRAP AU'da `KEYFRAME`, parametre seti içeren AU'da `CODEC_CONFIG` bayrağı konur.
  - 2 s'de bir PING gönderilir. Kontrol iş parçacığı PONG (RTT basar), STATS, REQUEST_IDR (sonraki IRAP'tan devam) ve BYE'ı işler.
  - Bitişte BYE gönderilir.
  - Çıkış: 0 başarı, 1 hata, 2 kullanım.
- `maya-testrecv --out F [--throttle-bps N] [--video-port P] [--control-port P] [--connect-timeout-ms 10000] [--expect-frames N]`
  - Akış: bağlan → HELLO gönder (sahte: HEVC 2944×1840 `NATIVE60|LOW_LATENCY`, refresh 60/120, decoder "maya-testrecv") → CONFIG al → video okuma (`StreamReassembler` + `write_area/commit`, 4 MiB scratch) → VIDEO_AU payload'larını dosyaya ekle.
  - Kontroller: seq sürekliliği, bilinen tip.
  - PING'e PONG ile yanıt verir. 1 s'de bir STATS gönderir (gerçek alım zaman damgalarıyla, decode/render alanları 0).
  - `--throttle-bps` token-bucket ile okuma hızını sınırlar.
  - Bitişte özet basar: kare, bayt, seq boşluğu, `now_us()-t_capture_us` p50/p99.
  - Çıkış: 0 tamam, 3 `--expect-frames` uyuşmazlığı, 1 hata.
- `tests/integration/roundtrip.sh`:
  - özel portlar 37183/37184, `--fps 240`
  - testsend arka planda, testrecv önde → `cmp` ile çıktı == `short_1472x920.hevc`
  - throttle'lı ikinci tur (`--throttle-bps 2000000`, `--frames 60`) → seq kesintisiz
  - ctest `unit` etiketi

### CMake ve presetler
- `host/CMakeLists.txt`:
  - `cmake_minimum_required(3.28)`, `project(maya_mirror_host VERSION 0.1.0 LANGUAGES C CXX)`, C++20 zorunlu, C11
  - `add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../protocol ${CMAKE_BINARY_DIR}/protocol)`
  - pkg-config `IMPORTED_TARGET`: `libdrm libva libva-drm xcb xcb-randr xcb-xfixes xcb-damage xcb-xinput libudev`, hepsi REQUIRED. Bağlanmaz, yalnızca bulunur ve mesaj basılır.
  - `find_package(GTest REQUIRED)`, `include(GoogleTest)`
  - `maya_warnings` INTERFACE hedefi
  - `MAYA_SANITIZE` seçeneği (debug presette ON)
  - `maya_tests` = `${MAYA_PROTO_TEST_SOURCES}` + `tests/unit/*.cpp`. `gtest_discover_tests(... PROPERTIES LABELS unit)`
  - `add_test(roundtrip …)` LABELS unit
- `host/CMakePresets.json` (version 6):
  - configure presetleri `debug` (Debug + sanitize), `release` (Release, -O2), `relwithdebinfo`; `binaryDir` = `${sourceDir}/build/${presetName}`, generator Ninja
  - build presetleri aynı adlarla
  - test presetleri: `debug` ve `release` (`output.outputOnFailure`, `filter.exclude.label = hw`)
- Kök `.clang-format`: `BasedOnStyle: LLVM`, `IndentWidth: 4`, `ColumnLimit: 100`.

---

## Görevler

### Görev 1 (alt ajan A): `protocol/`, TDD
- [ ] `protocol/tests/test_proto.cpp` ve `alloc_counter.{hpp,cpp}` önce yazılır.
  - Testler:
    - `Header.RoundTripAllTypes`, `Header.LenBounds0AndMax`, `Header.DecodeRejectsTypeZero`
    - `Sizes.AllStructs` (sizeof ve kritik offsetof)
    - `Payload.RoundTripEachStruct`
    - Reassembler: `ByteByByte`, `TwoMessagesOneFeed`, `SkipsUnknownTypes`, `PayloadTooLarge`, `ScratchTooSmall`, `PartialThenEof`, `ZeroCopyWriteAreaCommit`, `NoAllocationsOnHotPath` (header encode/decode + 1000 mesaj feed/next, `alloc_counter` farkı 0)
- [ ] Başarısızlığı görmek için `protocol/CMakeLists.txt`'in "top-level ise testleri de derle" kipi kullanılır: `cmake -S protocol -B /tmp/... && ctest`.
- [ ] `maya_proto.h`, `maya_proto_codec.hpp` uygulanır → testler yeşil, `-Werror -Wconversion -Wsign-conversion` temiz. Başlık C11 olarak da derlenir (`gcc -std=c11 -fsyntax-only -x c protocol/maya_proto.h`).
- [ ] `PROTOCOL.md`: tablolar, akış diyagramı (metin), hata davranışı, sürümleme kuralı.
- [ ] Commit `feat(protocol): add maya-proto v1 header, codec and tests`.

### Görev 2 (alt ajan B, Görev 1 ile paralel): `host/` iskeleti + `src/common`, TDD
- [ ] Önce testler: `tests/unit/test_config.cpp` (boş dosya → MissingRequired; yorumlar; inline yorum; bilinmeyen anahtar uyarısı; port 0/70000 → BadValue; bool varyantları; MissingFile → FileNotFound; `~` açılımı; `default_config_path` XDG), `test_result.cpp`, `test_unique_fd.cpp` (pipe ile kapanma doğrulaması), `test_log.cpp` (pipe'a `set_log_fd`, format regex, seviye filtresi, 2000 karakterlik mesajda kesme).
- [ ] CMake, presetler, `src/common/*`, `src/daemon/main.cpp` uygulanır.
- [ ] Görev 1'in `protocol/CMakeLists.txt`'i henüz yoksa bekle (en fazla ~10 dk yokla). Kendin YAZMA.
- [ ] `cmake --preset debug && cmake --build --preset debug && ctest --preset debug` ve release presetleri yeşil ve uyarısız.
- [ ] Commit `feat(host): add CMake skeleton, presets and common utilities`.

### Görev 3 (alt ajan C, Görev 1–2'den sonra): araçlar + Annex-B + entegrasyon
- [ ] `tests/unit/test_annexb.cpp` önce: sentetik NAL dizileri (3 ve 4 baytlık start code), VPS/SPS/PPS + IDR + 2 TRAIL; AU sayısı, IRAP bayrağı, parametre seti bayrağı, AU'ların dosyayı kaplaması; `short_1472x920.hevc` üzerinde AU sayısı = ffprobe kare sayısı (değer orkestra şefinden).
- [ ] `tools/common/{sock,annexb}`, `tools/testsend`, `tools/testrecv`, `tests/integration/roundtrip.sh`.
- [ ] Entegrasyon testi yeşil: `cmp` aynı, throttle turunda seq kesintisiz.
- [ ] Commit `feat(tools): add maya-testsend/testrecv and Annex-B splitter`.

### Görev 4 (orkestra şefi + gözden geçirici alt ajan): son kontrol
- [ ] Gözden geçirici (sonnet/medium): plan ↔ kod birebir uyum (isimler, sizeof, tip değerleri, PROTOCOL.md tutarlılığı), sıcak yolda tahsis, `-Werror` temizliği. Bulgular düzeltilir.
- [ ] `clang-format --dry-run --Werror` (protocol + host). README "Host derleme" bölümü.
- [ ] ilerleme.md, commit.
