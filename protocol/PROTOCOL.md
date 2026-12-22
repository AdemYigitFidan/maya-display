# maya-proto v1: Tel Protokolü

Tek doğru kaynak: `maya_proto.h` (yapılar) ve `maya_proto_codec.hpp` (kodlama, `StreamReassembler`). Bu belge onların açıklamasıdır. Çelişki olursa başlık dosyası geçerlidir.

## Genel kurallar
- Tüm tamsayılar **little-endian**. Tel düzeni, yapıların bellek düzenidir (`memcpy` ile kodlanır). Her alan doğal hizadadır, boşluklar açık `pad`/`reserved` alanlarıdır ve **0 gönderilir, alıcı yok sayar**.
- Her mesaj: 24 bayt başlık + `len` bayt payload. `len` en fazla `MAYA_MAX_PAYLOAD = 0xFFFFFF` (16 MiB - 1).
- Yön: H→T = host'tan tablete, T→H = tabletten host'a.

## Kanallar
| Kanal | Port | Taşınan mesajlar |
|---|---|---|
| Video soketi | 27183 (`MAYA_PORT_VIDEO`) | yalnızca `VIDEO_AU` (H→T) |
| Kontrol soketi | 27184 (`MAYA_PORT_CONTROL`) | geri kalan tüm mesajlar |

Her iki yol `adb reverse tcp:PORT tcp:PORT` ile kurulur; tablet `localhost`'a bağlanır, host dinler.

## Mesaj başlığı (`MayaMsgHeader`, 24 B)
| Alan | Tip | Offset | Not |
|---|---|---|---|
| `type_len` | u32 | 0 | `(tip << 24) \| len`; tip 0 geçersizdir |
| `seq` | u32 | 4 | Her soket ve yön için ayrı, 0'dan başlayan, mesaj başına +1 sayaç (tip fark etmez) |
| `t_capture_us` | u64 | 8 | Host `CLOCK_MONOTONIC` mikrosaniye. `VIDEO_AU`'da yakalama anı; diğerlerinde gönderim anı veya 0 |
| `flags` | u32 | 16 | Tipe özgü (aşağıda) |
| `reserved` | u32 | 20 | 0 |

`VIDEO_AU` bayrakları: `KEYFRAME = 1<<0`, `CODEC_CONFIG = 1<<1` (AU içinde VPS/SPS/PPS var), `REFINEMENT = 1<<2` (hareketsiz ekran iyileştirme karesi). Diğer tiplerde `flags` = 0.

## Mesaj tipleri
| Tip | Değer | Yön | Kanal | Payload |
|---|---|---|---|---|
| `HELLO` | 0x01 | T→H | kontrol | `MayaHello` |
| `CONFIG` | 0x02 | H→T | kontrol | `MayaConfig` |
| `VIDEO_AU` | 0x10 | H→T | video | HEVC Annex-B access unit (ham bayt) |
| `CURSOR_SHAPE` | 0x20 | H→T | kontrol | `MayaCursorShape` + w·h·4 B ARGB8888 |
| `CURSOR_POS` | 0x21 | H→T | kontrol | `MayaCursorPos` |
| `PING` | 0x30 | H→T | kontrol | `MayaPing` |
| `PONG` | 0x31 | T→H | kontrol | `MayaPong` |
| `REQUEST_IDR` | 0x40 | T→H | kontrol | `MayaRequestIdr` |
| `STATS` | 0x41 | T→H | kontrol | `MayaStats` |
| `BYE` | 0x7F | iki yön | kontrol | `MayaBye` |

## Payload düzenleri

### `MayaHello` (188 B)
| Alan | Tip | Offset | Not |
|---|---|---|---|
| `proto_version` | u16 | 0 | `MAYA_PROTO_VERSION` (1) |
| `android_api` | u16 | 2 | SDK düzeyi |
| `panel_w` | u16 | 4 | piksel |
| `panel_h` | u16 | 6 | piksel |
| `panel_ppi_x10` | u16 | 8 | PPI × 10 |
| `n_refresh` | u8 | 10 | geçerli `refresh_rates_x100` sayısı (≤ 8) |
| `n_codecs` | u8 | 11 | geçerli `codecs` sayısı (≤ 8) |
| `refresh_rates_x100` | u16[8] | 12 | Hz × 100 (60 Hz = 6000) |
| `codecs` | MayaCodecCap[8] | 28 | 8 × 12 B |
| `decoder_name` | char[64] | 124 | NUL sonlu, kesilmiş olabilir |

`MayaCodecCap` (12 B): `fourcc` u32 @0, `max_w` u16 @4, `max_h` u16 @6, `flags` u32 @8 (`MAYA_CAP_NATIVE60 = 1<<0`, `MAYA_CAP_LOW_LATENCY = 1<<1`).
FourCC değerleri: `hvc1` (HEVC), `av01` (AV1), `avc1` (AVC). İlk bayt en düşük bayttır.

### `MayaConfig` (20 B)
| Alan | Tip | Offset | Not |
|---|---|---|---|
| `session_id` | u32 | 0 | Her CONFIG'de artar |
| `codec_fourcc` | u32 | 4 | |
| `enc_w` | u16 | 8 | Kodlanan genişlik |
| `enc_h` | u16 | 10 | Kodlanan yükseklik |
| `logical_w` | u16 | 12 | Masaüstü mantıksal genişlik |
| `logical_h` | u16 | 14 | Masaüstü mantıksal yükseklik |
| `color_standard` | u8 | 16 | 1 = BT.709 |
| `color_range` | u8 | 17 | 0 limited, 1 full (varsayılan full, K-07) |
| `scale_filter_hint` | u8 | 18 | 0 = otomatik |
| `link_class` | u8 | 19 | 0 = USB 2.0, 1 = USB 3; yalnızca bilgi (S04 kararı, v1'e eklenen tek alan) |

### `MayaCursorShape` (12 B + piksel)
`shape_id` u32 @0, `w` u16 @4, `h` u16 @6, `hot_x` i16 @8, `hot_y` i16 @10. Ardından `w·h·4` bayt ARGB8888 (premultiplied değil: host, XFixes'ten gelen premultiplied pikseli un-premultiply ederek gönderir; bellekte B,G,R,A sırası, yani u32 little-endian `0xAARRGGBB`). Payload uzunluğu `12 + w·h·4` olmalıdır. Piksel baytları bellekte B,G,R,A sırasındadır: Android tarafı kanalları takas etmeli (swizzle) veya BGRA olarak yüklemelidir (`GL_BGRA_EXT`).

### `MayaCursorPos` (16 B)
`shape_id` u32 @0, `x` i32 @4, `y` i32 @8, `visible` u8 @12, `pad[3]` @13. Koordinatlar çıkışa göre `logical` masaüstü pikselidir (hotspot dahil değil; istemci hot_x/hot_y'yi çıkarır), kodlanmış kare boyutundan bağımsızdır.

### `MayaPing` (8 B)
`t0_host_us` u64 @0: host'un gönderim anı.

### `MayaPong` (24 B)
`t0_host_us` u64 @0 (PING'den aynen), `t1_client_rx_us` u64 @8 (tablet PING'i aldığında kendi saati), `t2_client_tx_us` u64 @16 (tablet PONG'u gönderdiğinde kendi saati).

### `MayaRequestIdr` (4 B)
`reason` u32 @0: 1 = `MAYA_IDR_REASON_DECODER_ERROR`, 2 = `_START`, 3 = `_CONFIG_CHANGE`.

### `MayaBye` (4 B)
`reason` u32 @0. Tanımlı değerler: `MAYA_BYE_REASON_NORMAL` (0) = normal kapanış, `MAYA_BYE_REASON_VERSION` (1) = sürüm uyuşmazlığı, `MAYA_BYE_REASON_INTERNAL` (2) = iç hata (ör. protokol hatası).

### `MayaStats` (1064 B)
`interval_ms`, `frames_recv`, `frames_decoded`, `frames_rendered`, `frames_dropped`, `decode_us_p50`, `decode_us_p95`, `render_us_p50`, `render_us_p95`, `n_samples` (hepsi u32, offset 0, 4, …, 36), ardından `samples[32]` @40.
`MayaFrameSample` (32 B): `seq` u32 @0, `pad` u32 @4, `t_recv_us` u64 @8, `t_decoded_us` u64 @16, `t_swap_us` u64 @24. Zaman damgaları tabletin kendi saatindedir. `n_samples` ≤ 32; fazlası yok sayılır.

### Kontrol soketinde sıra (H→T)
`CURSOR_POS` kuyruktaki mesajların önüne geçebilir: adını verdiği `shape_id`'nin `CURSOR_SHAPE` mesajından **önce** ulaşabilir ve bu yönde `seq` hattaki sırayla artmayabilir. İstemci tanımadığı `shape_id`'yi şekil gelene kadar tolere etmeli, `seq` sırasını zorunlu tutmamalıdır.

### `STATS` anlamı
- `frames_recv`, `frames_decoded`, `frames_rendered`, `frames_dropped` **oturum başından kümülatif** sayaçlardır (aralık başına değil). Aralık değeri için alıcı ardışık iki STATS'ın farkını alır. `interval_ms` iki STATS arasındaki süredir (nominal 1000).
- `decode_us_p50/p95` ve `render_us_p50/p95` son 64 örnek üzerinde **kayan pencere** yüzdeliğidir (aralığa özgü değil).
- `samples[]` tabletin gösterdiği (swap) son ≤ 32 kareyi **eskiden yeniye** sıralı taşır. Pencereler yalnızca kare hızı 32 fps'nin altındayken (nominal 1 s aralıkta) **çakışır**; daha yüksek hızda iki STATS arasındaki karelerin bir kısmı hiç bildirilmez, yani host CSV'si karelerin tamamı değil **örneklenmiş bir alt kümesidir**. Tabletin örnek halkası bağlantılar arasında silinmez; yeniden bağlanmadan sonraki ilk STATS önceki oturumun örneklerini taşıyabilir, host bunları yok sayar. Alıcı `seq` ile tekilleştirir (yalnızca daha önce görülenden yeni `seq`, sarmaya karşı `int32_t` farkıyla). `seq`, `VIDEO_AU` başlığındaki `seq` ile aynıdır; host `seq` → (`t_capture_us`, bayt, QP, tür) eşlemesini kendi tarafında tutar.
- `t_recv_us`, `t_decoded_us`, `t_swap_us` **tablet saatindedir** (CLOCK_MONOTONIC, µs). Host saatine çevrim `t_host = t_client - offset` (yukarıdaki saat farkı bölümü). Farklar `int64_t` ile alınır; iki farklı saatin işaretsiz değerleri doğrudan çıkarılmaz.
- Örnekler yalnızca kare ekrana verildiğinde (swap) yazıldığından normalde `t_swap_us != 0`'dır. `t_swap_us == 0` "henüz gösterilmedi" demektir ve alıcı bu örneği atlar.
- Uçtan uca gecikme (host CSV): `t_swap` (host saatine çevrilmiş) − `t_capture_us` (`VIDEO_AU` başlığı, host saati). `seq` host halka tamponunda bulunamazsa (512 kare sonra silinir) satır üretilmez, `unmatched` sayacı artar.

## Oturum akışı
```
Tablet                                   Host
  |-- video soketine bağlan (27183) ------>|
  |-- kontrol soketine bağlan (27184) ---->|
  |-- HELLO ------------------------------>|   proto_version kontrolü
  |<----------------------------- CONFIG --|   codec, boyut, renk
  |   (decoder'ı CONFIG'e göre kur)        |
  |<-------- VIDEO_AU (IDR, KEYFRAME|CODEC_CONFIG) (video soketi)
  |<-------- VIDEO_AU ... ------------------|
  |<----------------------------- PING ----|   her 2 s
  |-- PONG ------------------------------->|
  |-- STATS ------------------------------>|   1/s
  |-- REQUEST_IDR (decoder hatası) ------->|   host sonraki AU'yu IDR yapar
  |<----------------------------- CONFIG --|   (mod/çözünürlük değişimi)
  |-- REQUEST_IDR (reason 3) ------------->|
  |<-- BYE / BYE -->                       |   kapanış
```
1. Tablet önce video, sonra kontrol soketine bağlanır.
2. Tablet `HELLO` gönderir. Host sürümü kontrol eder, ardından `CONFIG` gönderir.
3. Host'un ilk `VIDEO_AU`'su IDR'dır ve `KEYFRAME | CODEC_CONFIG` bayrakları taşır.
4. Host her 2 s'de `PING` gönderir, tablet hemen `PONG` yanıtlar. Tablet saniyede bir `STATS` gönderir.
5. Tablet, decoder hatasında veya CONFIG değişince `REQUEST_IDR` gönderir. Host sonraki kareyi IDR olarak kodlar (kodlanmış P-kareleri atılmaz, K-14).
6. Her iki taraf kapanırken `BYE` gönderebilir.

### Saat farkı (NTP biçimi)
Host tarafında `PONG` alınma anı `t3_host_us` ise:
```
rtt    = (t3 - t0) - (t2 - t1)
offset = ((t1 - t0) + (t2 - t3)) / 2      // offset = tablet_saati - host_saati
```
Host zamanı = tablet zamanı − `offset`. En düşük RTT'li örnek tercih edilir (birkaç örnek üzerinden). `t0` ve `t3` host saatinde, `t1` ve `t2` tablet saatindedir. Ardışık işaretli farklar için `int64_t` kullanılır.

## Hata davranışı
- **Bilinmeyen tip** (geçerli başlık, bilinmeyen tip değeri): payload'ı tümüyle okunup atlanır, mesaj yok sayılır (ileri uyumluluk). `StreamReassembler::skipped_unknown()` sayar.
- **Boyutu scratch'ten büyük bilinmeyen tip** (`24 + len` > scratch, `len` <= `max_payload`): reassembler payload'ı tamponlamadan atlar (kalan baytlar gelirken düşürülür), `skipped_unknown()` artar, akış normal devam eder. Bilinen tip aynı durumda `ScratchTooSmall`'dir.
- **Kısa HELLO/CONFIG** (payload < `sizeof`): protokol hatasıdır; alıcı `BYE` (`MAYA_BYE_REASON_INTERNAL`) gönderip bağlantıyı kapatır.
- **Dizi sınırları:** alıcı indekslemeden önce `n_samples` ≤ 32, `n_refresh` ≤ 8, `n_codecs` ≤ 8 değerlerine kırpma (clamp) yapmak ZORUNDADIR.
- **Çağıran kuralı:** her `feed()`/`commit()` sonrası `next()` false dönene dek çekilmelidir; `feed()` taşması yapışkan `ScratchTooSmall`'dir.
- **`len > MAYA_MAX_PAYLOAD`** (veya reassembler'a verilen daha küçük `max_payload`): `PayloadTooLarge`. Bağlantı kapatılır.
- **Tip 0 (`BadHeader`)**: akış bozuk kabul edilir, bağlantı kapatılır.
- **`24 + len` scratch'ten büyük**: `ScratchTooSmall`, alıcı hatası; bağlantı kapatılır (taşma olmaz).
- Hata durumları yapışkandır: `StreamReassembler` hata verdikten sonra `next()` hep `false` döner.
- Akış ortasında EOF: kısmi başlık/payload tamponda kalır, `next()` `false` döner, mesaj teslim edilmez. Çağıran bağlantıyı temiz kapatır.
- **CONFIG, oturum ortasında değişirse**: tablet decoder'ı yeniden kurar ve `REQUEST_IDR` (reason 3) gönderir. Host sonraki AU'yu `KEYFRAME | CODEC_CONFIG` ile yollar.

## Sürümleme kuralı
- `MAYA_PROTO_VERSION` = 1. `HELLO.proto_version` host'unkiyle eşleşmezse host `BYE` (`MAYA_BYE_REASON_VERSION`) gönderir ve bağlantıyı kapatır.
- Mevcut alan taşınmaz, silinmez, yeniden anlamlandırılmaz. Yeni alanlar yalnızca yapıların **sonuna eklenir** ve sürüm artırılır. Yeni mesaj tipleri eski taraflarca atlandığı için sürüm artırmak gerektirmez, ancak anlam taşıyorsa artırılır.
- Alıcı, beklenenden uzun payload'ı kabul eder (ilk `sizeof` baytını okur); kısa payload'ı reddeder.
