# maya_mirror — İlerleme Kaydı (ilerleme.md)

> Her oturumun **başında** okunur, **sonunda** güncellenir. "Nerede kaldık" bilgisinin tek kaynağıdır.
> Durum değerleri: ⏳ BEKLİYOR · 🔄 DEVAM EDİYOR · ⏸ REBOOT BEKLİYOR · ✅ TAMAMLANDI · ⛔ BLOKE · ⏭ ATLANDI (koşullu)

## Durum Tablosu

| Oturum | Başlık | Durum | Tarih | Çıkış ölçütleri | Not |
|---|---|---|---|---|---|
| Faz 1 | Mimari kararlar (karar.md) + plan | ✅ | 2026-11-19 | karar.md, CLAUDE.md, sessions/ | Ön oturum |
| S01 | Altyapı + sanal ekran fizibilitesi (G1, G2) | ✅ | 2026-11-19 | 8/8 | G1 GEÇTİ (Yol A, reboot yok). DP-5 |
| S02 | Yakalama/kodlama fizibilitesi (G3, G4, G5, G11, G12, G13) | ⏳ | | | |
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
| Scanout FB formatı / modifier | — | S02 |
| VA import yolu (DRM_PRIME_2 / EGL) | — | S02 |
| SPS yolu (packed / rewrite) | — | S02 |
| Hız kontrolü yolu (CQP / VBR) | — | S02 |
| Tablet modeli / Android sürümü / SoC | Lenovo Idea Tab Pro / ? / Dimensity 8300 | Faz 1, S03 |
| Tablet HEVC çözücü adı | — | S03 |
| Codec (HEVC / AV1) | HEVC (geçici) | S03 |
| Renk aralığı | limited (geçici) | S03 |
| Panel modu (120 / 60 Hz) | — | S03 |
| Taşıma (adb / AOA) | adb (geçici) | S04 |
| Android SDK / NDK / AGP sürümleri | — | S03 |
| Kurulan apt paketleri | S01: `edid-decode`, `libdrm-tests` (modetest), `drm-info` | Her oturum |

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
