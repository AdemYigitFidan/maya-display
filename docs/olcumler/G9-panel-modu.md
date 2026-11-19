# G9 — Panel Modu (120 Hz seçimi)

- **Tarih:** 2026-11-19
- **Oturum:** S03
- **Araç:** `ProbeActivity cmd=modes` (`results/modes.json`, `docs/olcumler/ekler/tablet-modes.json`) + eşzamanlı `adb shell dumpsys SurfaceFlinger`.
- **Sonuç:** ✅ **GEÇTİ.** `preferredDisplayModeId` ile 120 Hz modu seçiliyor ve SurfaceFlinger gerçekten 120 Hz'e geçiyor.

## Modlar
- Display API (1'den başlar):
  - id1 = 144.00, id2 = **120.00**, id3 = 60.00, id4 = 30.00 Hz
  - Hepsi 1840×2944 (doğal yön dikey; uygulama yatayda 2944×1840)
- SurfaceFlinger (0'dan başlar): hwcId 0=144, 1=120, 2=60, 3=30.
- Boşta sistem paneli 30 Hz'e indiriyor (sistem varsayılanı, ZUI güç yönetimi).

## Ölçüm
| Faz | Uygulamanın isteği | Display API | SurfaceFlinger activeMode | decode p50 / p95 |
|---|---|---|---|---|
| a | yalnızca `Surface.setFrameRate(60, FIXED_SOURCE)` | 120 → 60 (faz sonunda) | **60 Hz** (hwcId 2) | 9.91 / 12.63 ms |
| b | `preferredDisplayModeId` = 120 Hz + `setFrameRate(60)` ipucu | 120 | **120 Hz** (hwcId 1) | 9.58 / 13.60 ms |
| c | `preferredDisplayModeId` = 60 Hz | 60 | 60 Hz | 9.11 / 11.03 ms |

- `setFrameRate(60)` tek başına paneli **60 Hz'e indiriyor**, 120 Hz'i seçtirmiyor. karar.md K-18'deki düzeltme (birincil mekanizma `preferredDisplayModeId`) doğrulandı.
- Çözme süresi panel hızından bağımsız (fark gürültü içinde). 120 Hz'in kazancı ekrana çıkış bekleme süresinde: en fazla 8.3 ms, 60 Hz'te 16.7 ms.

## Karar etkisi (K-18)
- 120 Hz, `WindowManager.LayoutParams.preferredDisplayModeId` = (panel çözünürlüğünde, refresh ≈120) ile seçilir. `setFrameRate(60, FIXED_SOURCE)` yalnızca ipucu olarak eklenir.
- 144 Hz kullanılmaz (K-18).
