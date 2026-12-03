# S07 — Stable pstate seviyeleri: kodlama süresi, CPU ve güç ölçümü

- Tarih: 2026-12-03 (ölçüm; görev tarihi 2026-11-26, makine yeniden başlatıldı, çekirdek 7.0.0-44-generic)
- Commit tabanı: 38fe174 (spike ayrıca `spike(s07): ...` commit'inde)
- Donanım: Ryzen 7 8845HS, Radeon 780M (VCN4), render node `/dev/dri/renderD129` (sysfs'ten dinamik bulundu), Mesa 25.2.8
- Kod: `spikes/S07-pstate/pstate_bench.cpp`, derleme `spikes/S07-pstate/build.sh` (ürün statik kütüphaneleri `host/build/relwithdebinfo/*.a` ile bağlanır, yeniden derlenmedi). Ham veri: `spikes/S07-pstate/results.csv`.
- Komutlar:
  ```
  spikes/S07-pstate/build.sh
  timeout 420 spikes/S07-pstate/build/pstate_bench 2 > spikes/S07-pstate/results.csv
  ```
- Yöntem: Her seviye için ayrı bir amdgpu bağlamı (ctx) açılır, `AMDGPU_CTX_OP_SET_STABLE_PSTATE` ile ayarlanır ve `GET` ile doğrulanır (tüm seviyeler doğrulandı). Ürünün `HevcEncoder`'ı 2944×1840, CQP QP 26 ile kullanıldı; girdi 3 sentetik NV12 yüzeyi (gürültülü doku, döngüsel). Desen A: 60 fps tempolu 600 kare (ilk IDR kare istatistiğe girmez). Desen B: 250 ms'de bir kare, 40 kare (yazı yazma benzeri). Desen A sırasında eşzamanlı tek iş parçacıklı tamsayı/hash döngüsü (CPU kıyası) ve 200 ms'de bir `power1_average` örneği; `pp_dpm_*` bölümünde 3 kez okundu. Seviyeler arasında 2 sn dinlenme, tüm tarama 2 kez. Masaüstü açıktı (Claude CLI), bu sentetik test için kabul edildi.
- Not: Sentetik gürültü içerik gerçek masaüstünden çok daha fazla bit üretir (~75 MB/s), bu yüzden mutlak süreler gerçek ekrandan (G5: PEAK'te p95 4,37 ms) yüksektir. Seviyeler arası göreli fark anlamlıdır.

## Sonuçlar (tek tek tekrarlar, süreler µs)

| Tur | Seviye | set_us | A p50 | A p95 | A max | B p50 | B p95 | B max | CPU kıyası (Mop/s) | Kodlayıcı CPU (s/s) | Güç A (W) | Güç B (W) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | none | 7 | 10504 | 11389 | 12258 | 15346 | 15664 | 19282 | 850.9 | 0.021 | 10.59 | 7.32 |
| 1 | standard | 11950 | 6057 | 6152 | 6465 | 6165 | 6316 | 7216 | 800.9 | 0.017 | 19.93 | 17.66 |
| 1 | min_sclk | 11387 | 6075 | 6171 | 6379 | 6180 | 6310 | 8313 | 841.3 | 0.016 | 19.04 | 16.03 |
| 1 | min_mclk | 11637 | 6055 | 6189 | 6733 | 6081 | 6247 | 8615 | 798.7 | 0.017 | 20.82 | 26.62 |
| 1 | peak | 11763 | 6697 | 6901 | 9736 | 6780 | 6945 | 9393 | **109.2** | 0.060 | 34.64 | 35.76 |
| 2 | none | 4 | 13617 | 13780 | 15561 | 15272 | 15856 | 20272 | 878.7 | 0.020 | 11.37 | 10.04 |
| 2 | standard | 15693 | 6078 | 6176 | 6268 | 6336 | 7048 | 8496 | 865.7 | 0.017 | 21.30 | 16.63 |
| 2 | min_sclk | 16270 | 6087 | 6223 | 6346 | 6225 | 6935 | 8286 | 821.0 | 0.018 | 19.03 | 16.62 |
| 2 | min_mclk | 11497 | 6067 | 6173 | 6262 | 6136 | 6541 | 8697 | 835.1 | 0.017 | 20.97 | 19.13 |
| 2 | peak | 12710 | 6060 | 6174 | 6264 | 6349 | 7054 | 9262 | 862.5 | 0.017 | 39.72 | 34.74 |

Kodlayıcı CPU = (süreç CPU − kıyas iş parçacığı CPU) / duvar saati. A ve B desenlerinin p50/p95/max değerleri encode_us (µs).

## DPM durumu (tempolu çalışma sırasında, `*` işaretli seviye)

| Seviye | vclk | sclk | mclk | fclk |
|---|---|---|---|---|
| none | 800 MHz | 800 MHz | 1000 MHz (mclk satırı) | 500 MHz |
| standard | 2400 MHz | 938 MHz | 2800 MHz | 1960 MHz |
| min_sclk | 2400 MHz | 800 MHz | 2800 MHz | 1960 MHz |
| min_mclk | 2400 MHz | 938 MHz | 2800 MHz | 1960 MHz |
| peak | 2400 MHz | 2700 MHz | 2800 MHz | 1960 MHz |

(Sütun sırası: pp_dpm_vclk, pp_dpm_sclk, pp_dpm_mclk, pp_dpm_fclk; ham çıktı CSV'de. none'da pp_dpm_mclk/fclk satırları 800/1000/500 MHz görünüyor.)

## Yorum

1. **NONE yavaş:** VCN 800 MHz'te kalıyor, A deseninde p95 11,4–13,8 ms (hedef ≤ 8 ms'yi aşıyor), seyrek B deseninde 15,7–15,9 ms: saat kareler arasında düşüyor ve sıçrama gecikmesi ekleniyor.
2. **STANDARD, MIN_SCLK ve MIN_MCLK üçü de VCN saatini 2400 MHz'e çıkarıyor** ve p95'i ~6,2 ms'ye düşürüyor (A), seyrek B desende de ~6,3–7,0 ms. Yani seyrek desen belirgin biçimde fayda görüyor (15,7 → 6,3–7,0 ms). Sentetik içerikte PEAK'ten farkları yok; PEAK'in ek bir kazancı ölçülmedi (PEAK p95 6,17–6,90 ms).
3. **CPU etkisi:** Ayrı CPU kıyası NONE'a göre STANDARD/MIN_SCLK/MIN_MCLK'de fark yaratmadı (800–865 vs 851–879 Mop/s, ölçüm gürültüsü içinde). PEAK'te 1. turda kıyas 109 Mop/s'e düştü (~8× yavaş, 3,5× iddiasıyla uyumlu ve daha kötü), 2. turda ise 862 Mop/s ile normaldi. PEAK etkisi kararsız (aralıklı); aynı durum sorunun doğrulanamayan kısmı: tekrarlanabilirlik zayıf, ama risk gerçek.
4. **Güç:** NONE ~10–11 W, STANDARD/MIN_SCLK/MIN_MCLK ~19–21 W (A), PEAK 35–40 W. Seyrek desende de yüksek saat sabit kalıyor (16–19 W, min_mclk 1. turda 26,6 W aykırı); bu "boşta bile yüksek saat" bedeli ürün tarafında ClockBoost'un Idle'da NONE'a dönmesiyle (set_boost(false)) karşılanır.
5. **set_pstate süresi:** ilk ayarda 4–7 µs (NONE'a ilk atama, değişim yok), diğer seviyelerde 11–16 ms (saat/yönetim yazılımı gecikmesi). Active/Idle geçişinde bu gecikme dikkate alınmalı (ilk karede yakalanmaz, önceden ısıtmak gerekir).

## Öneri

- **MIN_SCLK(2) veya STANDARD(1) kullan; PEAK'ten vazgeç.** İkisi de VCN'i 2400 MHz'e alıp p95'i ~6,2 ms'ye indiriyor (≤ 8 ms hedefi karşılanıyor, G5 gerçek içerikte beklenen ~4 ms'ye yakın), CPU kıyasını bozmuyor ve gücü PEAK'in yarısında tutuyor. MIN_SCLK en düşük sclk'yi (800 MHz) sabitlediği için en düşük güçle aynı kodlama süresini veriyor (19,0 W, STANDARD 19,9–21,3 W); fark küçük, ama MIN_SCLK ilk tercih, STANDARD yedek.
- Seyrek (yazı yazma) desen de fayda görüyor (15,7 → ~6,3 ms), dolayısıyla Idle'da bile NONE'a dönmeden önce kısa bir bekleme (hysteresis) ve Active'e geçişte erken boost gerekir: set süresi ~12–16 ms.
- Sysfs vclk-only yolu (power_dpm_force_performance_level=manual + pp_dpm_vclk üst seviye) gerekmedi; denenmedi (kullanıcı onaylı udev kuralı gerektirir).
- Uyarı: ürün koduna geçmeden önce gerçek ekran içeriğiyle (düşük bit hızı) tekrar ölçülmeli; PEAK'in 1. turdaki CPU çöküşü tekrarlanmadı ama olasılık dışı bırakılamaz.
