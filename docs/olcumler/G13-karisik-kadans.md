# G13 — Karışık Yenileme Kadansı (eDP 144 Hz ↔ DP-5 59.84 Hz)

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **Betik:** `spikes/S02-fbprobe/run_g13.sh`. Özet: `spikes/S02-fbprobe/logs/g13-summary.txt`.
- **Sonuç:** ✅ **GEÇTİ.** İki eDP hızında da DP-5 içerik kadansı pratikte kusursuz (%<1 tekrar). **K-23 varsayılanı: kilit KAPALI** (eDP 144 Hz'te kalır).

## Yöntem
1. **Flip aralıkları (G3 verisi, TearFree on, DP-5 kaydırma):** eDP 144 Hz'te değişim aralığı p50 16.712 ms, p95 16.716 ms, ±1 ms dışı %0.2. Flip kadansı ekran saatine kilitli ve düzgün.
2. **İçerik kadansı:**
   - DP-5'te 60 fps video (`ffplay testsrc2`) oynatılırken DP-5 kmsgrab ile 15 s kaydedildi (QP 16).
   - Kareler 368×230 griye indirgendi, ardışık kareler karşılaştırıldı.
   - Değişmeyen kare = tekrar (durma).

| eDP hızı | kare | tekrar | tekrar dizileri |
|---|---|---|---|
| 144 Hz | 900 | 6 (%0.67) | 1–2 kare, dağınık |
| 60 Hz | 900 | 4 (%0.44) | tek bir 4 karelik dizi |

## Yorum
- Fark ihmal edilebilir. Tekrarların bir kısmı ffplay'in kendi zamanlamasından kaynaklanıyor.
- Teorik not:
  - eDP 60.00 Hz iken Mutter 60.00 Hz boyar, DP-5 ise 59.84 Hz tarar (G1). Bu, ≈6 s'de bir içerik karesinin atlanmasına yol açabilir (atlamalar bu yöntemle görünmez).
  - eDP 144 Hz'te Mutter 144 Hz boyar ve DP-5 en güncel kompozisyonu alır. Atlama yok, ±3.5 ms faz titremesi var.
  - Bu nedenle 144 Hz'in DP-5 için en az 60 Hz kadar iyi olması beklenir.
- Kullanıcı laptopta 144 Hz kullanıyor. Kilidin varsayılan olarak açılması için bir gerekçe yok.

## Karar etkisi
- **K-23:** `lock_edp_60hz=false` varsayılanı kesinleşti. Seçenek S11'de yine sunulur.
