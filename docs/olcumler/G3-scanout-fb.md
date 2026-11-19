# G3 — Scanout FB Davranışı

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **Ortam:** kernel 7.0.0-43, Mesa 25.2.8, amdgpu DDX 23.0, GNOME 46 X11. Sanal çıkış DP-5 / DisplayPort-4, 2944×1840@59.84, CRTC 368 (index 1), primary plane 149. eDP 1920×1080@144.
- **Araç:** `spikes/S02-fbprobe/fbprobe` (cap_sys_admin). Matris betiği `spikes/S02-fbprobe/run_g3.sh`, ham loglar `spikes/S02-fbprobe/logs/g3-*.log|csv`.
- **Sonuç:** ✅ **GEÇTİ (koşullu).** TearFree **on** zorunlu: çıkışa ait, mod boyutunda, tek düzlemli, DCC'siz FB. Ancak FB_ID değişimi yalnızca DP-5 içeriği değiştiğinde olmuyor (aşağıda "Kritik bulgu").

## TearFree × içerik matrisi (10 s, 599 vblank)

| TearFree | FB boyutu | Modifier | Düzlem | Dönen buffer | static* | scroll | video |
|---|---|---|---|---|---|---|---|
| auto | **4864×1840** (eDP+DP-5 ortak, SRC 1920,0 2944×1840) | `0x0200000010437b04` GFX11 TILE 27 + **DCC + DCC_RETILE** | **3** (pitch 19456 / 5120 / 5120) | 3 | 215 değişim | 595 | 598 |
| off | 4864×1840 (ortak) | aynı | 3 | 3 | 265 | 592 | 596 |
| **on** | **2944×1840** (çıkışa özel) | **`0x0200000010401b04`** GFX11 TILE 27, **DCC yok** | **1** (pitch 11776) | **2** | 229 | 596 | 598 |

\* "static" ölçümü kirli: önceki senaryodan kalan pencere animasyonları ve Claude CLI'ın eDP'deki dönen göstergesi etkiledi. Aşağıya bakın.

- `auto`, bu sistemde `off` gibi davranıyor (dönüşümsüz CRTC).
- Kaydırma ve videoda değişim aralığı p50 = 16.712 ms, %0.2–1 dışı. Yani her vblank'te bir flip var.
- Diğer modlarda (TearFree on) FB tam mod boyutunda: 2208×1380, 1960×1224, 1472×920 (G5 logları). Plane SRC = FB.

## Kritik bulgu: FB_ID ve XDamage, DP-5 değişimini ayırt etmiyor
| Deney | DP-5 FB değişimi (10 s) | Root XDamage olayı | DP-5 dikdörtgenine değen |
|---|---|---|---|
| Yalnızca **eDP**'de `xterm yes` kaydırma, DP-5'te değişen hiçbir şey yok | **598 / 599** (16.712 ms) | 480 / 8 s, **hepsi tam ekran (4864×1840)** | 480 / 480 |
| DP-5'te kaydırma | 598 / 599 | 480, hepsi tam ekran | 480 / 480 |

- Araçlar: `spikes/S02-xdamage/xdamage_probe.c` (XDamage RawRectangles, root) ve fbprobe.
- **Neden:** GNOME 46 Mutter X11, `GLX_EXT_buffer_age` olmasına rağmen her karede tüm sahneyi yeniden çiziyor ve tam ekran hasar bildiriyor. DDX TearFree, hasara değen her CRTC'yi flip ediyor.
- **Sonuç:** Laptop ekranında herhangi bir hareket varken DP-5 de 60 Hz'te "yeni kare" üretiyor. İçerik aynı kalıyor.
- **Ölçülen maliyet** (`spikes/S02-vaenc/logs/k05-identical.*`): aynı içerikli P-kare **117 bayt** (0.06 Mbps), ancak VCN süresi ≈8.9 ms. Bant genişliği önemsiz, maliyet VCN gücü.
- **Karar etkisi (K-05):** Kare tetikleyicisi "vblank + FB_ID değişimi" olarak kalır. "Boşta sıfır iş", tüm masaüstü durağanken geçerli. Laptop kullanılırken DP-5 için aynı içerikli kareler kodlanır ve gönderilir (117 B, referans zinciri korunur). GPU tile-diff ile kodlamayı atlama, S13 güç ölçümüne bağlı bir opsiyonel optimizasyon olarak kaydedildi.

## Diğer bulgular
- **vblank `EBUSY`:** Çıkış açıldıktan veya mod değiştirildikten hemen sonra `drmWaitVBlank` birkaç yüz ms boyunca `EBUSY` dönüyor, sonra yetkisiz kullanıcıda bile çalışıyor (S01'deki "sudo gerekiyor" yorumu yanlıştı, sebep zamanlamaydı). Ürün: vblank beklemesi `EBUSY`'de 50 ms aralıkla yeniden denenir.
- **Plane özellikleri** (`SRC_*`, `CRTC_*`) yalnızca `DRM_CLIENT_CAP_ATOMIC=1` ile görünüyor (yalnızca okuma, yan etkisiz).
- **FB handle'ları** yalnızca `CAP_SYS_ADMIN` ile dönüyor. Yetkisiz `GetFB2` w/h/fourcc/modifier'ı yine veriyor (handles=0).

## Ek: gerçek boşta ölçümü (tüm masaüstü durağan, kullanıcı dokunmadı)
- `logs/g3-true-idle.log`: 25 s'de (1497 vblank) **56 FB değişimi**. Hepsi kısa patlamalar halinde: ~52 ardışık kare (≈0.9 s) + 6 s ve 0.87 s'lik boşluklar. 10 s'de XDamage 3 olay.
- Değişim, vblank'lerin ≈%3.7'si. Kaynak periyodik sistem yeniden çizimleri (saat, bildirim, terminal güncellemesi).
- Masaüstü durağanken pratikte boşta. KPI "boşta uyanış ≈0" bu tanımla ölçülür: yalnızca hasar patlamaları sırasında uyanılır.
