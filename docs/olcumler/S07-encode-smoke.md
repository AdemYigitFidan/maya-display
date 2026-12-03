# S07 — Renk dönüşümü + HEVC kodlama + hız kontrolü (donanım doğrulaması)

- **Tarih:** 2026-12-03
- **Oturum:** S07
- **Commit:** `0c1ae14` (son düzeltme dalgası)
- **Ortam:** kernel 7.0.0-44, Mesa 25.2.8 radeonsi, VA-API 1.20, VCN4 (AMD 780M). `relwithdebinfo` derleme (sanitizer yok). Kullanıcı **durağan masaüstünde** çalıştırdı. `edid_firmware` ayarlı, hw ikililerine `setcap`. Sanal çıkış DP-5, TearFree on.
- **Ham veri (nihai koşu, MIN_SCLK):** [`boost_minsclk.log`](ekler/s07/final/boost_minsclk.log), [`noboost.log`](ekler/s07/final/noboost.log), `encode_smoke_{2944x1840,2208x1380,1960x1224,1472x920,levels}.csv` (`docs/olcumler/ekler/s07/final/`).
- **İlk koşu (PEAK, reddedildi):** [`boost.log`](ekler/s07/boost.log), [`noboost.log`](ekler/s07/noboost.log).
- **Saat yükseltme seviyesi seçimi:** [`S07-pstate-olcum.md`](S07-pstate-olcum.md).

## Sonuç: ✅ GEÇTİ

| Çıkış ölçütü | Hedef | Ölçülen |
|---|---|---|
| Birim testler | yeşil | **217/217** (debug ve relwithdebinfo) |
| encode_smoke native 2944×1840, toplam p95 | ≤ 8 ms | **3.78 ms** (p50 3.68, max 4.35) |
| encode_smoke 1472×920, toplam p95 | ≤ 3 ms | **1.34 ms** (p50 1.26) |
| 2208×1380 toplam p95 | (bilgi) | 2.61 ms (p50 2.31) |
| 1960×1224 toplam p95 | (bilgi) | 2.14 ms (p50 1.94) |
| CPU (kaydırma pencereleri, 28.0 s) | < %5 | **%1.26** (0.352 s) |
| verify_stream.sh (5 akış) | B yok, SPS doğru, P tavanı | **5/5 PASS** |
| verify: B-kare | yok | yok (5 akışın hepsi, reorder 0) |
| verify: SPS | hedeflerle aynı | tam aralık, BT.709, hedefler eşleşiyor |
| verify: en büyük Normal P | ≤ tavan | 35 / 22 / 21 / 21 / 17 KB, hepsi mod tavanının altında |
| verify: QP aralığı | — | 19–26 |
| verify: seviyeler (levels segmenti) | full range | Y min 0, Y max 255 |
| ffplay oynatma | hatasız | renkler doğru, akıcı |
| koşu sonu | DPM auto, çıkış kapalı | `power_dpm_force_performance_level=auto`, `disconnected` |

**ffplay okunabilirlik notu:** Kullanıcı yazıyı "okunmuyor / sıkışık" buldu. 1:1 kare kırpmaları (f300, f402) QP 20–23'te keskin ve okunaklı, artefakt yok. Neden: ffplay 2944→1920 küçültüyor ve native mod tablette %100 ölçekte. Kodlama sorunu değil. Varsayılan mod / ölçek S12'de (bkz. `ilerleme.md`).

## Saat yükseltme karşılaştırması (native 2944×1840, toplam p95)

| Yöntem | Native p95 | Native p50 | 1472×920 p95 | CPU | Sonuç |
|---|---|---|---|---|---|
| **MIN_SCLK** (nihai, K-08) | **3.78 ms** | 3.68 ms | 1.34 ms | **%1.26** | ✅ |
| PEAK (ilk koşu) | 4.37 ms | — | 1.91 ms | %6.27 | ❌ CPU ≥ %5 (PEAK tüm saatleri sabitler, APU güç bütçesini çalar) |
| Yok | 9.26 ms (ilk koşuda 8.97) | 8.86 ms | 2.95 ms (ilk koşuda 2.67) | %1.19 (ilk koşuda %1.10) | ❌ native > 8 ms |

Ek bilgi (PEAK koşusu): ffmpeg `hevc_vaapi` 600 kare, PEAK yokken user+sys 2.7 s, PEAK'te 13.1 s. Ayrıntı: `S07-pstate-olcum.md`.

## Donanım bulguları

| Bulgu | Değer |
|---|---|
| AMD render node | **renderD129** (renderD128 = NVIDIA). Kod dinamik bulur, sabit yazılmaz |
| `stable_pstate` yetkisi | Render node üzerinde **yetkisiz kullanıcıya açık** (setcap'siz de Ok). sysfs yolu EACCES (udev yazılmadı) |
| `set_pstate` ioctl süresi | **10–16 ms** (ölçülen 9.9–12 ms). Yardımcı iş parçacığında yapılır, yakalama iş parçacığı bloklanmaz |
| DPM geri dönüşü | Koşu sonunda `auto` |
| IDR boyutu, native, QP 22 / 30 / 40 | **288 / 132 / 49 KB** (HwEncode, 288585 / 132319 / 49412 B) |
| Mesa SPS yeniden yazımı | Hedeflerle eşleşiyor (conformance window dahil) |
| NV12 girdisi | Bağlam render-target listesinde olması gerekmiyor |
| `vaSyncBuffer` | Mevcut |
| Akış yapısı | Yalnızca I ve P, B yok. Zorla IDR ortasında ve 1472×920'ye yeniden yapılandırma çalışıyor |
| HwConvert | fb_unique=2, imports=2, hits=118. Evict/reimport OK. Kaynak uyumsuzluğu EINVAL |
