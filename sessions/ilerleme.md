# maya_mirror — İlerleme Kaydı (ilerleme.md)

> Her oturumun **başında** okunur, **sonunda** güncellenir. "Nerede kaldık" bilgisinin tek kaynağıdır.
> Durum değerleri: ⏳ BEKLİYOR · 🔄 DEVAM EDİYOR · ⏸ REBOOT BEKLİYOR · ✅ TAMAMLANDI · ⛔ BLOKE · ⏭ ATLANDI (koşullu)

## Durum Tablosu

| Oturum | Başlık | Durum | Tarih | Çıkış ölçütleri | Not |
|---|---|---|---|---|---|
| Faz 1 | Mimari kararlar (karar.md) + plan | ✅ | 2026-11-19 | karar.md, CLAUDE.md, sessions/ | Ön oturum |
| S01 | Altyapı + sanal ekran fizibilitesi (G1, G2) | ✅ | 2026-11-19 | 8/8 | G1 GEÇTİ (Yol A, reboot yok). DP-5 |
| S02 | Yakalama/kodlama fizibilitesi (G3, G4, G5, G11, G12, G13) | ✅ | 2026-11-19 | 7/7 | 6 kapı GEÇTİ (G3/G5 koşullu). Mutter tam ekran hasarı ve VCN saat bulguları |
| S03 | Tablet fizibilitesi (G6, G8, G9, G10) | ⏳ | | | |
| S04 | Taşıma fizibilitesi (G7) + Faz 0 kapanışı | ⏳ | | | |
| S05 | Protokol + host iskeleti | ⏳ | | | |
| S06 | Host: sanal çıkış + yakalama + kare saati | ⏳ | | | |
| S07 | Host: renk + kodlama + hız kontrolü | ⏳ | | | |
| S08 | Host: taşıma + kontrol + imleç | ⏳ | | | |
| S09 | Android istemci çekirdeği | ⏳ | | | |
| S10 | Uçtan uca entegrasyon + KPI-r1 | ⏳ | | | |
| S11 | Yaşam döngüsü otomasyonu | ⏳ | | | |
| S12 | Büyütme | ⏳ | | | |
| S13 | Sağlamlaştırma + performans + KPI-r2 | ⏳ | | | |
| S14 | Paketleme + belgeler + v1.0.0 | ⏳ | | | |
| S15 | (Koşullu) Opsiyonel iyileştirmeler | ⏳ | | | S04'te karar verilir |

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
| Tablet modeli / Android sürümü / SoC | Lenovo Idea Tab Pro / ? / Dimensity 8300 | Faz 1, S03 |
| Tablet HEVC çözücü adı | — | S03 |
| Codec (HEVC / AV1) | HEVC (geçici) | S03 |
| Renk aralığı | limited (geçici) | S03 |
| Panel modu (120 / 60 Hz) | — | S03 |
| Taşıma (adb / AOA) | adb (geçici) | S04 |
| Android SDK / NDK / AGP sürümleri | — | S03 |
| VCN encode süresi / saat | Native p95: 9.18 ms (DPM auto, vclk 800 MHz) / 4.12 ms (vclk 2400 MHz). Saat yükseltme mekanizması S07'de | S02 |
| Kurulan apt paketleri | S01: `edid-decode`, `libdrm-tests` (modetest), `drm-info`. S02: `libva-dev`, `vainfo`, `xdotool` | Her oturum |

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
