# G5 — VCN4 Kare Başı Kodlama Süresi

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **Araç:** `spikes/S02-vaenc/vaenc`. Yol: KMS dmabuf → VA surface → VPP (BGRX → NV12, BT.709 limited) → HEVC EncSlice CQP 26, low-delay P, 1 referans, tek slice.
- **Ölçülen süre:** vblank sonrası import + VPP + encode (vaMapBuffer'a kadar). 300 kare, ilk kare hariç. Kaydırma içeriği.
- **Betik:** `spikes/S02-vaenc/run_g5_modes.sh`. Loglar: `spikes/S02-vaenc/logs/g5-*`.
- **Sonuç:** ✅ **GEÇTİ (koşullu).**
  - Varsayılan güç yönetimiyle native p95 = **9.18 ms** (> 8 ms hedef).
  - VCN saati yükseltilince native p95 = **4.12 ms**.
  - 2× modu her iki durumda hedefte.
  - Koşul: akış sırasında VCN saatini yükselten bir mekanizma (S07).

## Varsayılan DPM (`auto`). Ölçüm sırasında vclk = sclk = **800 MHz** (en düşük kademe)

| Mod | coded | toplam p50 | p95 | max | P-kare ort. |
|---|---|---|---|---|---|
| 2944×1840 | 2944×1840 | 9.09 ms | 9.18 ms | 9.24 ms | 11.5 KB |
| 2208×1380 | 2208×1384 | 5.51 | 5.61 | 6.22 | 11.8 KB |
| 1960×1224 | 1960×1224 | 4.56 | 4.69 | 5.14 | 12.0 KB |
| 1472×920 | 1472×920 | **2.76** | **2.89** | 3.03 | 11.1 KB |

- Süre piksel sayısıyla doğrusal: ≈1.68 ns/piksel.
- VPP süresi ≈0.02 ms görünüyor, çünkü GPU'da encode ile aynı kuyrukta. Gerçek ölçü toplam süre.
- İlk ~15 kare ≈5.2 ms sürüyor, sonra güç yönetimi saati indiriyor.

## DPM `high` (geçici, `spikes/S02-setup/dpm_high_test.sh`, sonra `auto`'ya döndü). vclk = **2400 MHz**, sclk = 2700 MHz

| Mod | toplam p50 | p95 | max |
|---|---|---|---|
| 2944×1840 | **3.81 ms** | **4.12 ms** | 5.60 ms |
| 2208×1380 | 2.40 | 2.54 | 3.50 |
| 1960×1224 | 2.03 | 2.22 | 3.09 |
| 1472×920 | 1.32 | 1.51 | 2.24 |

## Kalite kademesi (`VAEncMiscParameterBufferQualityLevel`, native, varsayılan DPM)
| quality | 0 | 1 | 2 | 4 | 8 | 16 | 32 |
|---|---|---|---|---|---|---|---|
| p50 (ms) | 9.06 | 10.76 | 9.05 | 10.35 | 11.01 | 9.02 | 9.05 |

Hızı belirleyen saat, kalite kademesi değil. Ürün varsayılanı: kademe belirtilmez (0).

## Aynı içerikli kareler (yalnızca eDP aktif, DP-5 değişmiyor; G3 kritik bulgu)
- P-kare **117 bayt** (p50), maks. 2015 → **0.06 Mbps**. Süre yine ≈8.9 ms (VCN çalışıyor).

## AV1 / H.264 kaba karşılaştırma (aynı kaynak, VAAPI çöz → kodla, async_depth 1, 600 kare)
| Kodlayıcı | duvar süresi | kare başı (çözme dahil) |
|---|---|---|
| hevc_vaapi QP 26 | 3.54 s | 5.9 ms |
| **av1_vaapi QP 128** | **3.20 s** | **5.3 ms** |
| h264_vaapi QP 24 L5.2 | 3.55 s | 5.9 ms |

Doğrudan libva AV1 spike'ı yazılmadı (yöntem farkı). AV1 kodlaması bu donanımda HEVC'den ≈%10 hızlı. Nihai codec kararı S03'te tablet çözme süreleriyle (G6) birlikte verilir.

## Karar etkisi
- **K-08:** VCN4 hedefi donanım olarak rahatça karşılıyor, darboğaz güç yönetimi. Akış aktifken VCN saatini yükseltme mekanizması S07'de seçilir:
  - (1) amdgpu context stable-pstate ioctl (`AMDGPU_CTX_OP_SET_STABLE_PSTATE`, PEAK/STANDARD)
  - (2) udev ile yetki verilmiş sysfs `power_dpm_force_performance_level=manual` + yalnızca `pp_dpm_vclk` yüksek kademe
  - (3) hiçbiri olmazsa varsayılan saatte ≈9.2 ms kabul edilir (KPI bütçesi yine tutuyor, §3.2)
- **G5 yedeği gerekmedi:** varsayılan mod native kalır.
