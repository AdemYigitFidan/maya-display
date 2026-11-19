# G2 — Konnektör ↔ Fiziksel Port Eşlemesi

- **Tarih:** 2026-11-19
- **Oturum:** S01
- **Sonuç:** GEÇTİ (belirsizlik notuyla). Seçilen konnektör **DP-5** (xrandr adı: G1'de doğrulanacak, beklenen `DisplayPort-4`).

## Donanım
- HP Victus by HP Gaming Laptop 16-s1xxx, Ryzen 7 8845HS, kernel 7.0.0-43-generic
- AMD 780M: PCI `0000:05:00.0`, bu açılışta `card2`. Kodda sabit yazılmaz; vendor `0x1002` ile bulunur.
- NVIDIA RTX 4050: `card1`, tek konnektör `HDMI-A-1`. Laptopun fiziksel HDMI portu buna bağlı.
- Type-C: yalnızca **1 port** (`/sys/class/typec/port0`, usb5/usb6 kök hub'ları)

## AMD konnektör topolojisi (`modetest -M amdgpu -c -e`, `drm_info`)

| Konnektör | ID | Encoder | Durum | Olası CRTC |
|---|---|---|---|---|
| eDP-1 | 378 | 377 (TMDS) → CRTC 364 | connected | 0xf |
| DP-1 | 386 | 384 | disconnected | 0xf |
| DP-2 | 393 | 392 | disconnected | 0xf |
| DP-3 | 399 | 398 | disconnected | 0xf |
| DP-4 | 405 | 404 | disconnected | 0xf |
| DP-5 | 411 | 410 | disconnected | 0xf |
| Writeback-1 | 417 | 416 (Virtual) | — | 0xf |

Ek olarak 4 adet DPMST encoder'ı var (422–425). Toplam 4 CRTC.

## Çıkarım
- Laptopun harici görüntü çıkışları: NVIDIA'daki HDMI ve tek USB-C (DP alt-mode). Bu yüzden DP-1…DP-5 içinden **en fazla bir tanesi** fiziksel porta (USB-C) bağlı, kalan ≥4 konnektör karta bağlı değil.
- Sysfs'te konnektörden Type-C portuna bağlantı yok (`typec` link yok). Bu yüzden hangisinin USB-C olduğu yazılımla kesinleştirilemedi.
- Kullanıcının harici bir monitörü yok, bu yüzden fiziksel test yapılamadı.

## Seçim: DP-5
- En yüksek numaralı konnektör seçildi. Tipik olarak düşük numaralar gerçek portlara atanır, ancak bu bir varsayım.
- Risk düşük:
  - Tablet bir DP sink değildir. USB-C'ye takılı tablet, DP-5 USB-C'ye bağlı olsa bile bir sink oluşturmaz, yani çakışma olmaz.
  - Kullanıcı ileride USB-C'ye gerçek bir monitör takarsa ve bu DP-5 ise, gerçek sink emüle sink'in yerini alır. Bu durumda `hostd.conf: connector=` farklı bir DP-N'ye çevrilir. Tek satırlık bir değişiklik (karar.md §8).
- **Doğrulama fırsatı:** USB-C'ye bir monitör takma imkânı olursa `cat /sys/class/drm/card*-DP-*/status` ile eşleme kesinleştirilir ve bu belge güncellenir.
