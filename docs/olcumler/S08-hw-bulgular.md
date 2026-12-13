# S08 donanım bulguları — 2026-12-13

Oturum S08, Task 11: donanım testlerinin gerçek masaüstünde ilk koşusu. Ham loglar `docs/olcumler/ekler/s08/` altında. Ölçüm araçları (`vbl_probe.c`, `pstate_hold.c`) `ekler/s08/tools/` altında. İkisi de ürün kodu değil, yalnızca ölçüm için.

Ortam:
- Ryzen 7 8845HS / 780M, kernel 7.0.0-44, Mesa 25.2.8, GNOME 46 X11.
- eDP 1920×1080@144.
- Sanal çıkış: DP-5 / DisplayPort-4, 2944×1840@60, `edid_firmware` çalışma zamanında.
- Bağlantı: USB 2.0 referans. Bu koşularda tablet takılı değildi; istemci `maya-testrecv` ya da test içi sahte tabletti.

## 1. Geçen donanım testleri

| Test | Sonuç |
|---|---|
| HwLoop.DeferredCaptureIteratesNotRecurses | ✅ |
| HwStream.BuildDestroyCyclesNoLeak (4 döngü, döngü başına fd eşit) | ✅ |
| HwStream.TearFreeOnAfterEnable | ✅ |
| HwSession.BadVersionGetsByeVersion / NoHelloTimesOutAndRecovers / ClientDropReturnsToWait / StopSignalSendsBye | ✅ (en az bir koşuda) |
| HwK14.BusyStops / IdrRequestYieldsKeyframe / NoEncodedFrameDropped | ✅ (run 2) |

## 2. Hata: oturum ilk IDR'den sonra kare göndermiyor

**Belirti:**
- `maya-hostd --no-adb` ile `maya-testrecv` birlikte çalışıyor. Sanal çıkışta xterm sürekli kayıyor; `xwininfo` ile x=2000 doğrulandı.
- 9 s boyunca 0 ya da 1 kare gidiyor.

**Tanı sayaçları** (`health loop:` satırı, commit 8137271), log `ekler/s08/repro-lost-vblank-hostd.log`:

```
resolved KMS path: connector_id=411 crtc_id=368 crtc_index=1 plane_id=149; output rect 1920,0 2944x1840
health loop: wakeups=549 damage=549 damage_filtered=0 drm_wakeups=0 vblanks=0 fb_changes=0 captured=0
             arms=1 arm_skips=549 | pacer=Active busy=0 dirty=0 pending_idr=1 want_vblank=1 vblank_pending=1
```

**Sonuç:**
- Tek bir vblank olay isteği kabul edildi ama olay hiç gelmedi.
- FrameLoop'ta kayıp olaydan kurtulma yolu yoktu; döngü sonsuza dek bekledi.
- Hasar olayları, çıkış dikdörtgeni ve gönderici "meşgul" bayrağı doğru çalışıyordu.

**Düzeltmeler:**

| Commit | İçerik |
|---|---|
| 38cad2c | FrameLoop kayıp-vblank bekçisi: 100 ms içinde olay gelmezse yeniden istenir; arka arkaya 10 kayıpta ETIMEDOUT → RestartPolicy. İstekler `this` yerine benzersiz jeton taşır; bu, eski döngünün geç olayıyla oluşabilecek gizli use-after-free'yi de kapatır. RandR olayında yeniden isteme. Oturum, zinciri kurmadan önce CRTC'nin canlı vblank vermesini bekler (`wait_vblank_live`). |
| 3abbc17 | Settle süresi 10 s. Engelleyen döngü yoklaması kaldırıldı. |

## 3. Açık sorun: DP-5 CRTC'si açıldıktan sonra vblank üretmeyebiliyor (aralıklı)

Ölçüm daemon'dan **bağımsız** bir süreçten yapıldı: `vbl_probe`, `/dev/dri/card2` üzerinde pipe 1'e engelleyen relative-1 `drmWaitVBlank` gönderiyor.

| Koşu | İlk canlı vblank | Not |
|---|---|---|
| HwK14 (BoostPolicy Off, enable + 1.5 s bekleme) | ~3.4 s | İlk bekleme 3 s'de EBUSY verdi; sonra her bekleme başarılı |
| HwK14 + dışarıdan MIN_SCLK tutma | canlı | Saat yükseltme etken değil (çürütüldü) |
| HwK14 + 50 ms'de bir `xrandr` yoklaması | ~3.4 s | RandR yoklaması etken değil (çürütüldü) |
| Oturum (settle 3 s) | yok | 3 s boyunca EBUSY; oturum vazgeçti |
| Oturum (settle 10 s), 22:04 | yok | 10 s boyunca vblank yok |
| Oturum (settle 10 s), 22:06, `timeline.sh` | **67 ms** | **532 kare / 9 s, seq_gaps=0, gecikme p50 3.4 ms, p99 4.6 ms** (USB'siz, yerel) |
| HwSession+HwK14 run 3, 22:07 | 3 açılışın 3'ünde yok | HwK14 testleri de başarısız oldu |

- Çekirdek logunda her modeset'te `REG_WAIT timeout 1us * 100 tries - dcn31_program_compbuf_size line:141` görülüyor. Bu uyarı başarılı koşularda da var.
- `No EDID found on connector: DP-5` zararsız; EDID'i `edid_firmware` sağlıyor.
- Kök neden **bilinmiyor**. Aday: amdgpu DC'nin zorla açılan DP çıkışında OTG/vblank'i her zaman başlatamaması, olası etken hızlı enable/disable art arda gelmesi. Ölçümle karakterize edilecek (bkz. §5).

## 4. Olay: GNOME Shell masaüstünü çizmeyi bıraktı (22:07)

- **Ne oldu:** Run 3'te sanal çıkış 10 s içinde vblank vermeden üç kez açılıp kapandı, daha önce de onlarca kez açılıp kapanmıştı. Ardından GNOME Shell masaüstünü çizmeyi bıraktı ve ekranda yalnızca imleç kaldı.
- **gnome-shell logu, 22:07:29:**
  ```
  meta_display_get_monitor_in_fullscreen: assertion 'monitor >= 0 && monitor < n_logical_monitors' failed
  meta_monitor_manager_get_logical_monitor_from_number: assertion ... failed
  meta_workspace_get_work_area_for_monitor: assertion 'logical_monitor != NULL' failed
  ```
- **Donanım durumu normaldi:** eDP açık, DP-5 kapalı, DPMS açık, geride çalışan test süreci yok.
- **Kurtarma:** Kullanıcı Ctrl+Alt+F3 ile konsola geçti, Ctrl+Alt+F1 ile masaüstüne döndü. VT geçişi ekranı yeniden kurdu. Veri kaybı ve kalıcı sistem değişikliği yok.
- **Ürün için anlamı:** Sanal çıkışın hızlı ve tekrarlı açılıp kapanması Mutter'ın monitör yöneticisini bozabiliyor. Gerçek kullanımda tablet takılıp çıkarıldığında ya da bir akış yeniden kurulduğunda bu **asla** olmamalı.

## 5. Sonraki adımlar (S08 Task 11'in devamı)

1. **Spike: enable/disable karakterizasyonu.** N açılışta ilk canlı vblank süresi dağılımı. Etkenler: kapat→aç arası bekleme, TearFree açık/kapalı, çıkışa çizim yapılıp yapılmaması, `xrandr` ile mod yeniden uygulama.
   - Ekranı etkilediği için **yalnızca kullanıcı onayıyla ve kullanıcı hazırken** çalıştırılır.
   - Art arda açılışlar arasında yeterli bekleme bırakılır.
2. **Ürün tarafı, çıkış yaşam döngüsü güvenliği:**
   - Başarısız bir açılıştan sonra yeniden denemeler arasında artan bekleme (backoff) ve üst sınır.
   - Settle başarısız olursa gerekirse modu yeniden uygulama.
   - Mutter'ı hızlı aç/kapa döngüsüne sokmama.
3. **Donanım testleri:** Testler arasında çıkışın oturması için bekleme. RESOURCE_LOCK zaten var. Koşular kullanıcıyla planlanır.

## 6. Kök neden araştırması (2026-12-13, yeniden başlatma sonrası)

Üç alt ajan yalnızca okuyarak araştırma yaptı. Raporları SDD defterinde (git dışı). Özet:
- **Sistem incelemesi:**
  - DP-5, Type-C/DP alt-mode bağlantısı değil; boşta duran bir DCN bağlantısı.
  - IPS, PSR, Replay, ABM ve VRR kapalı ya da yok.
  - Xorg DDX `drmmode_do_crtc_dpms cannot get last vblank counter` veriyor.
  - Tek çekirdek WARNING'i Xorg'un DPMS atomic commit'inde (`dcn31_program_compbuf_size`).
- **Web araştırması:**
  - `dcn31_program_compbuf_size` REG_WAIT bilinen bir sorun; düzeltmesi RFC aşamasında.
  - `amdgpu.virtual_display` gerçek çıkışları kapattığı için elendi.
  - Mutter'ın `logical_monitor` assert'leri hızlı hotplug'da bilinen bir hata.
- **Yerel geçmiş:** Açma kodu S06'dan beri değişmedi. S01 ve S06 vblank'i açılıştan 2–6 s sonra ölçtüğü için geç başlamayı göremezdi.

Deneyler tek döngülük ve kullanıcı onaylıydı; döngüler arasında en az 13 s bekleme vardı. Araçlar `ekler/s08/tools/`, loglar `ekler/s08/characterize/` altında.

| Deney | Yöntem | Sonuç |
|---|---|---|
| A/B/C (`enable_characterize.sh`) | sysfs on, `xrandr --current` ile izleme, `xrandr --auto` yedeği | Mutter 3 s'de açmadı. `xrandr --auto` sonrası dpms=Off, disabled. Yalnızca TearFree yazımı açtı (vblank 5,7 s). İlk turda GNOME assert'i geldi, betik kendini durdurdu |
| D | sysfs on, Mutter D-Bus izleme 10 s | **Mutter monitörü hiç listelemedi.** sysfs `on` X'e bildirilmiyor |
| E | D + tek `xrandr` yoklaması | Yoklama **2,0 s** sürdü. Mutter 15 ms'de listeledi ve **kendisi açtı** (0,3 s). İlk blocking bekleme 3 s takıldı, sonra 16,5 ms kararlı. Assert'ler kapatırken geldi |
| F2 | E + Mutter açmayınca `ApplyMonitorsConfig` + sürekli yoklama fırtınası | Mutter bu kez 10 s'de **kendisi açmadı**. `ApplyMonitorsConfig` 1 s içinde dpms=On yaptı. İlk bekleme 3 s takıldı, sonra fırtınaya rağmen kararlı 16,6 ms. **Yoklama vblank'i öldürmüyor** |
| G | F2, ama olay modlu istek ve 100 ms'de bırak+yenile (`vbl_probe_ev`) | Apply 12 168 ms. 2 istek kayboldu. Sayaç 268 437 360 → 352 323 440'a sıçradı. **12 580 ms'den itibaren kesintisiz** (Apply'dan 0,41 s sonra). 94 teslim, 2 bırakma |

**Kök neden (kanıtlı):** Modeset (Mutter apply, TearFree) CRTC'nin vblank sayacını sıçratıyor. Öncesinde ya da sırasında verilmiş bir istek ulaşılamaz bir sayıyı hedefliyor: olay modunda hiç teslim edilmiyor, blocking modda 3 s zaman aşımına giriyor. Daha önceki hatalar bununla açıklanıyor:
- **FrameLoop'un tek kayıp olayı:** 38cad2c'den önce kurtarma yoktu.
- **Settle'ın 10 s'de başarısız olması:** `VblankWaiter` bekleyen isteği hiç yenilemiyordu.

**Kararlar** (karar.md K-01/K-11, §13 2026-12-13):
- Sanal çıkış Mutter DisplayConfig D-Bus üzerinden açılır/kapatılır; host'a GIO eklendi.
- Tek yoklama yapılır, bekleme döngüleri yoklamasız sorgu kullanır.
- İki açılış arasında 5 s bekleme zorunlu.
- Settle'a da 100 ms yenileme eklenir.
