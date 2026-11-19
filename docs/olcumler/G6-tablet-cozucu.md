# G6 — Tablet Donanım Çözücüsü (Idea Tab Pro)

- **Tarih:** 2026-11-19
- **Oturum:** S03
- **Cihaz:**
  - Lenovo TB373FU (Idea Tab Pro), Android **16** (API 36)
  - `ro.board.platform=mt6897`, `ro.soc.model=MT8792`
  - Build `TB373FU_ROW_OPEN_USER_M21.814_A16_ZUI_17.5.10.107_ST_260908`
  - Panel 2944×1840 (doğal yönü dikey: 1840×2944), modlar 144/120/60/30 Hz
- **Araç:**
  - `spikes/S03-probe-app` (AGP 9.5.0, Gradle 9.6.0, compileSdk 36)
  - `run_probe.sh decode-matrix` ve odaklı tekrarlar
  - Ham veri: `spikes/S03-probe-app/results/`, `docs/olcumler/ekler/tablet-caps.json`, `tablet-media_codecs_c2.xml`
- **Akışlar:** `docs/olcumler/test-akislari/` (S02). Native akışlar gerçek VCN4 çıktısı, diğer modlar yazılım düşük gecikme kodlayıcıları.
- **Ölçüm:** AU başına `queueInputBuffer` → `onOutputBufferAvailable` süresi (ms). 60 fps sabit besleme, 600 kare, ilk 5 kare hariç. Çıkış SurfaceView'a `releaseOutputBuffer(idx, nanoTime)` ile.
- **Sonuç:** ✅ **GEÇTİ (koşullu).**
  - 4 modun hepsi, HEVC, AV1 ve H.264 için donanımda 60 fps çözülüyor: 60/60 koşu 600/600 kare, ≈60.1 fps, 0 hata.
  - Gecikme hedefi (p95 ≤ 8 ms) **tutmadı:** native HEVC p50 ≈10, p95 ≈13 ms. KPI bütçesi yine de tutuyor (§3.2).
  - Yedek (2208×1380 tavan) gerekmedi.

## Yetenekler (`caps.json`, `media_codecs_c2.xml`)

| Bileşen | FEATURE_LowLatency | Boyut | Performans noktası | `areSizeAndRateSupported(·,60)` 4 mod |
|---|---|---|---|---|
| `c2.mtk.hevc.decoder` | ❌ | 16–4096 × 16–2176 | 3840×2160@60 | ✅✅✅✅ |
| **`c2.mtk.hevc.decoder.lowlatency`** | ✅ | aynı | 3840×2160@60 | ✅✅✅✅ |
| `c2.mtk.av1.decoder` / `.lowlatency` | ❌ / ✅ | aynı | 3840×2160@60 | ✅ |
| `c2.mtk.avc.decoder` / `.lowlatency` | ❌ / ✅ | 64–4096 × 64–2176 | 3840×2160@60 | ✅ (level 5.2 gerekmeden) |

- Blok sınırı 34 816 MB / 2 088 960 MB/s. Native 21 160 MB × 60 = 1.27 M MB/s, sınırın içinde.
- `getAchievableFrameRatesFor` (ölçülmüş aralık, bilgi amaçlı, tutarsız): native HEVC 53.6–116, AV1 25.5–56 fps. Gerçek ölçüm 60 fps'i rahatça tutturdu.
- **Vendor parametreleri:** 37 adet `vendor.mtk.vdec.*` / `vendor.mtk.ext.vdec.*`. Doğrudan bir "low latency" anahtarı yok. İlgi çekenler: `vendor.mtk.vdec.cpu.boost.mode.value`, `…bq.guard.interval.time.value`, `…vpp.*` (kare enterpolasyonu ve ölçekleyici; kapalı kalmalı).
- Yazılım çözücüler (`c2.android.*`) en fazla 1920×1088, kullanılmaz.

## Yapılandırmalar
- cfg0: yok
- cfg1: `low-latency=1`
- cfg2: `low-latency=1` + `vdec-lowlatency=1` + `operating-rate=32767`
- cfg3: cfg2 + `vendor.mtk.vdec.cpu.boost.mode.value=1`
- cfg4: yalnızca `operating-rate=32767`

## Matris (cfg 2, p50 / p95 ms, normal bileşen; tamamı `results/decode-matrix.log`)

| Mod | HEVC | AV1 | H.264 |
|---|---|---|---|
| 2944×1840 | 9.95 / 13.87 | 10.34 / 12.98 | 8.58 / 11.90 |
| 2208×1380 | 8.74 / 11.82 | 9.76 / 13.05 | 7.56 / 9.77 |
| 1960×1224 | 8.30 / 11.78 | 9.22 / 12.57 | 6.70 / 9.81 |
| 1472×920 | 6.78 / 10.42 | 7.01 / 9.95 | 6.25 / 10.29 |

- cfg0 ve cfg1 tüm modlarda ≈15–19 ms (native).
- cfg1, yani yalnız `low-latency`, etkisiz. Etkiyi yapan **operating-rate** (cfg4 ≈ cfg2), muhtemelen çözücünün DVFS/saat ayarı üzerinden.
- `.lowlatency` bileşeni matriste normal bileşen + cfg2 ile aynı seviyede: native HEVC 10.50 / 13.69. Duman testinde bir kez 7.14 / 9.78 ölçüldü. Koşular arası varyans ±2–3 ms.
- Tutulan kare (`held_before_first_output`) 1–2, `max_in_flight` 2–3. Yani çözücü en fazla 1 kare geride.

## Odaklı tekrar (native, 3 koşu ortalaması, `results/focused-native.log`)

| | cfg2 p50 / p95 | cfg3 p50 / p95 | cfg4 p50 / p95 |
|---|---|---|---|
| H.264 | 8.54 / 11.43 | 8.02 / 10.84 | 7.92 / 11.04 |
| HEVC | 10.11 / 13.30 | 9.55 / 12.71 | 8.96 / 12.96 (\*) |
| AV1 | 9.88 / 13.31 | 9.77 / 12.49 | 10.52 / 13.60 |

(\*) Bir koşuda çözücü 206. karede `CodecException 0x80000000` verip Released durumuna düştü. 87 koşuda tek olay. Ürünün kurtarma yolu (yeniden oluştur + REQUEST_IDR) zorunlu.

## Kalite / bit karşılaştırması (VCN4, aynı kaynak, SSIM)

| Kodlayıcı | QP | Mbps (60 fps) | SSIM |
|---|---|---|---|
| hevc_vaapi | 22 | 4.9 | 0.9954 |
| hevc_vaapi | 26 | 3.9 | 0.9948 |
| h264_vaapi | 16 | 11.6 | 0.9956 |
| h264_vaapi | 20 | 7.8 | 0.9940 |

Aynı SSIM için H.264 ≈2–2.3 kat bit gerektiriyor. Referans HEVC kaynaklı olduğu için ölçüm biraz HEVC lehine, ama fark yine büyük.

## Codec kararı (K-09)
- **HEVC birincil kalır.**
  - AV1, HEVC'den ne çözmede (fark ≈0) ne de kodlamada (≈0.6 ms) ≥ 2 ms iyi. Kurala göre AV1'e geçilmez.
  - H.264 çözmede ≈1.5–2 ms hızlı, ama ≈2 kat bit gerektiriyor. Hareketli içerikte kareler büyür: aktarımda +2–3 ms ve P-kare tavanına daha sık çarpma, yani daha düşük metin kalitesi. Net kazanç yok. H.264 yedek kalır.
- **Çözücü:** `c2.mtk.hevc.decoder.lowlatency`. FEATURE_LowLatency'yi bildiren tek bileşen; gecikmesi normal bileşenle eşit. Yedek: `c2.mtk.hevc.decoder`.
- **Anahtarlar:** `low-latency=1`, `vdec-lowlatency=1`, `operating-rate=32767`. `vendor.mtk.vdec.cpu.boost.mode.value=1` ≈0.5 ms kazandırıyor (gürültü sınırında). S13'te güç/gecikme ölçümüne bırakıldı.
