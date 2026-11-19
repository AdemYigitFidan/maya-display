# G10 — Conformance Window Kırpması

- **Tarih:** 2026-11-19
- **Oturum:** S03
- **Akışlar:** `crop_{2944x1840,2208x1380,1960x1224,1472x920}.hevc`. Siyah zemin, en dışta 2 px kırmızı ve içte 2 px yeşil halka. libx265 kayıpsız, doğru conformance window (S02 README).
- **Yöntem:**
  - `ProbeActivity cmd=show`, `c2.mtk.hevc.decoder.lowlatency`
  - SurfaceView videoyu tam ekrana ölçekliyor (16:10 → 16:10)
  - screencap ve `analyze_png.py crop` ile her kenarda dıştan içe 6 piksel
- **Sonuç:** ✅ **GEÇTİ.** Dört modda da dört kenar simetrik. Halka tam kenarda başlıyor, çöp satır ya da sütun yok. 2208×1380'de alt kenar (kırpılan kenar) üst kenarla birebir aynı.

| Mod | Ölçek | Kenar dizisi (dıştan içe, 4 kenar aynı) | Yorum |
|---|---|---|---|
| 2944×1840 | 1:1 | `R R G G K K` | Tam: 2 px kırmızı, 2 px yeşil, sonra siyah ✅ |
| 2208×1380 | 1.333× | `R R ~ G G ~` (255,24,0)(253,31,0)(142,103,0)(50,193,7) | 2 px → ≈2.7 px, bilinear karışım ✅ |
| 1960×1224 | 1.502× | `R R R G G G` | 2 px → 3 px ✅ |
| 1472×920 | 2.0× | `R R R R G G` | 2 px → 4 px ✅ |

Analizcideki "MISMATCH" etiketi yalnızca 1:1 kalıbını arıyor. Ölçekli modlarda halka genişliği ölçek oranıyla birebir büyümüş, yani beklenen davranış.

## Karar etkisi
- MTK çözücü conformance window'u doğru uyguluyor. S07'de host'un kendi packed SPS'indeki kırpma (coded `align(w,64)×align(h,16)`) bu çözücüyle uyumlu olacak.
- GLES ölçek filtreleri (S12) için kaynak, kırpılmış görünür boyuttur.
