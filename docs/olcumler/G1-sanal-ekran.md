# G1 — Sanal Ekran Fizibilitesi (SERT KAPI)

- **Tarih:** 2026-11-19
- **Oturum:** S01
- **Sonuç:** ✅ **GEÇTİ, Yol A (çalışma zamanı, reboot yok).** Yol B ve Yol C denenmedi, gerek kalmadı.

## Ortam
- HP Victus 16-s1xxx, kernel 7.0.0-43-generic, Secure Boot açık, lockdown=integrity
- GNOME 46 X11, amdgpu DDX 23.0, Mesa 25.2.8
- AMD 780M: `card2` (PCI 0000:05:00.0). Kart betiklerde vendor `0x1002` ile bulundu.
- Konnektör: **DP-5** (DRM), xrandr adı **DisplayPort-4**, CRTC 368 (index 1). Seçim gerekçesi: G2.
- Betikler ve ham loglar:
  - `spikes/S01-g1/g1_runtime_test.sh` → `logs/g1-20261119-183928-DP-5.log`
  - `spikes/S01-g1/g1_cycle_test.sh` → `logs/g1-cycles-20261119-184418-DP-5.log`
- vblank ölçüm aracı: `spikes/S01-vblank/vblank_probe.c`

## EDID
- Üretici: `host/tools/edid/gen_edid.py`, 12 test geçti.
- `edid-decode --check` → **PASS, uyarı yok**.
- İlk sürümden düzeltilenler:
  1. CTA-861 uyumluluğu için zorunlu 640×480@60 eklendi (established timing). Video Capability Data Block (QS=1, IT/CE underscan) eklendi, underscan bayrağı açıldı.
  2. Range Limits yatayı 50→**30**–120 kHz yapıldı (640×480'in 31.5 kHz'i kapsansın diye).
  3. Üretici kodu `MYA` → **`MMR`**. `MYA`, hwdata pnp.ids'de "Monydata" firmasına kayıtlı ve GNOME monitörü "Monydata 13"" olarak gösteriyordu. `MMR` kayıtlı değil. GNOME artık "MMR 13"" gösteriyor.
- Mod listesi (kernel sysfs, X): 2944x1840 (tercih edilen, 59.95), 2208x1380 (59.92), 1960x1224 (59.95), 1472x920 (59.85), 640x480 (60.00/59.94).

## Yol A — çalıştırılan komutlar
```bash
sudo install -D -m644 host/tools/edid/maya-ideatabpro.bin /lib/firmware/edid/maya-ideatabpro.bin
echo 'DP-5:edid/maya-ideatabpro.bin' | sudo tee /sys/module/drm/parameters/edid_firmware
echo on  | sudo tee /sys/class/drm/card2-DP-5/status      # aç
xrandr --output DisplayPort-4 --mode 2944x1840 --rate 60 --right-of eDP
xrandr --output DisplayPort-4 --off                        # kapat (1)
echo off | sudo tee /sys/class/drm/card2-DP-5/status      # kapat (2): GERÇEKTEN disconnected
```

## Sonuçlar

| Kontrol | Sonuç |
|---|---|
| sysfs `status` (`on` sonrası) | `connected` |
| sysfs `modes` | 4 DTD + 640x480 |
| RandR | `DisplayPort-4 connected`, 5 mod, X'in okuduğu EDID: üretici MMR, isim MAYA-IDEATAB |
| `xrandr --listmonitors` | `1: +DisplayPort-4 2944/274x1840/171+1920+0` |
| GNOME Ayarlar > Ekranlar | ✅ 2. ekran olarak görünüyor ("MMR 13""), eDP'nin sağında, Join modunda (kullanıcı teyidi + ekran görüntüsü) |
| vblank 2944x1840, 600 kare | mean **16.7122 ms**, std **0.0029 ms**, min 16.705, max 16.719, missed **0** → 59.837 Hz |
| vblank 1472x920, 600 kare | mean 16.7394 ms, std 0.0058 ms, missed 0 → 59.739 Hz |
| Açma/kapama (`status=off` ile) | **5/5**: on → connected, 5 mod, monitör aktif, MMR. off → disconnected, RandR disconnected, Monitors: 1 |

## Önemli bulgular (sonraki oturumları etkiler)
1. **Kapatma `status=off` ile yapılmalı, `detect` ile değil.** İlk turda `echo detect` sonrası 5/5 durumda konnektör `connected` kaldı. amdgpu emüle sink'i tutuyor ve detect yine bağlı raporluyor. GNOME böyle bir çıkışı kendiliğinden yeniden açabilir. Doğru çift: aç = `on`, kapat = `off`. karar.md K-01 buna göre güncellendi.
2. **Sistematik saat sapması −%0.19.** Ölçülen yenileme, modun nominal değerinden her iki modda aynı oranda düşük (59.949 → 59.837, 59.851 → 59.739). Muhtemel neden: sanal sinyal için GPU pixel-clock kaynağının yuvarlaması. Kararsızlık yok (std < 6 µs).
   - Etkisi: host kare hızı ≈ 59.84 fps. Tablette "hemen çiz" render'ı (K-17) bunu doğal karşılar. 120 Hz panelde yaklaşık 5–6 saniyede bir kare, bir panel yenilemesi fazla ekranda kalır. Görsel etkisi ihmal edilebilir, S10'da gözlenecek.
3. **vblank ioctl yetkisi.** CRTC index 1 için yetkisiz kullanıcıda `drmWaitVBlank` → `EBUSY`, sudo ile çalışıyor. eDP'de (index 0) yetkisiz de çalıştı. S06: `maya-hostd` zaten `CAP_SYS_ADMIN` ile çalışacak. Yine de `drmCrtcQueueSequence` alternatifi ve yetki davranışı S06'da test edilmeli.
4. **`edid_firmware` parametresi reboot'ta sıfırlanır.** Kalıcılık için seçenekler S11/S14'te kesinleşecek:
   - (a) açılışta root yetkili tek seferlik systemd servisi `maya-edid.service` parametreyi yazar (GRUB veya initramfs gerekmez, önerilen)
   - (b) GRUB drop-in ile `drm.edid_firmware=` (initramfs hook gerekir)
5. **Emüle sink çalışma zamanında oluşuyor.** K-01'deki "yalnızca açılışta oluşabilir" riski gerçekleşmedi. `video=DP-N:e` gerekmiyor.
6. **sysfs `status` dosyası root'a ait.** `maya-hostd`'nin yazabilmesi için udev kuralı gerekiyor (S06 taslak, S11 nihai). Kullanıcı şu an `video` grubunda değil.

## Sistemde kalanlar ve geri alma
- `/lib/firmware/edid/maya-ideatabpro.bin` → kalıcı. Geri alma: `sudo rm /lib/firmware/edid/maya-ideatabpro.bin`
- `/sys/module/drm/parameters/edid_firmware = DP-5:edid/maya-ideatabpro.bin` → reboot'ta sıfırlanır. Hemen geri alma: `echo '' | sudo tee /sys/module/drm/parameters/edid_firmware`
- `card2-DP-5/status` = `off` (force off) → reboot'ta sıfırlanır. Normal duruma dönüş: `echo detect | sudo tee …/status` (emüle sink nedeniyle bu "connected" gösterebilir; reboot en temiz yoldur).
- GRUB, initramfs ve udev değişikliği **yok**.
