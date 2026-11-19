# G8 — Renk Aralığı (limited / full)

- **Tarih:** 2026-11-19
- **Oturum:** S03
- **Cihaz:** Idea Tab Pro, Android 16.
- **Akışlar:**
  - `color_bars_limited_tag.hevc` / `color_bars_full_tag.hevc`: aynı pikseller (Y = 16 / 235 / 0 / 255, Cb = Cr = 128), libx265 kayıpsız
  - Etiket: `color_range` tv / pc, BT.709
  - Probe'un WxH dosya adı kuralı için tablete `…_2944x1840.hevc` adıyla kopyalandı
- **Yöntem:**
  - `ProbeActivity cmd=show`, çözücü `c2.mtk.hevc.decoder.lowlatency` cfg2
  - SurfaceView 1:1 (2944×1840 panel)
  - `adb exec-out screencap -p` ve `spikes/S03-probe-app/analyze_png.py color` ile çubuk başına ortalama RGB
- **Sonuç:** ✅ **GEÇTİ.** Hem limited hem full doğru işleniyor. Bit akışındaki `video_full_range_flag`, `MediaFormat`'taki `KEY_COLOR_RANGE` ipucundan önce geliyor (iki koşuda da format LIMITED verildi).

| Akış | Y=16 | Y=235 | Y=0 | Y=255 | Beklenen |
|---|---|---|---|---|---|
| limited etiketli | 0 | **255** | 0 (kırpıldı) | 255 (kırpıldı) | 16→0, 235→255 ✅ |
| full etiketli | ≈20 | **235** | 0 | 255 | dört değer ayrı ✅ (16→20 küçük sapma) |

## Not
- İlk denemede tüm çubuklar 0 çıktı. Sebep bir probe hatasıydı (dosya adında `WxH` yok → NPE, hiç çizilmedi). Bit akışı host'ta doğru (`ffmpeg` → PNG kontrolü). Adlandırma düzeltilince sonuçlar doğru çıktı.
- Bu doğrulama **SurfaceView (HWC)** yolu için geçerli. Ürün, AImageReader + EGLImage + GL_TEXTURE_EXTERNAL_OES kullanıyor (K-17). Orada YUV→RGB dönüşümünü GPU sürücüsü buffer dataspace'ine göre yapar. Bu yol için aynı desenle **S09'da yeniden doğrulama zorunlu**.

## Karar etkisi (K-07)
- Varsayılan **full range** (`video_full_range_flag=1`, VPP çıkışı `VA_SOURCE_RANGE_FULL`). Masaüstü RGB 0–255 kayıpsız seviyelerle taşınır, 219 seviyeye sıkıştırılmaz.
- **Koşul:** S09'da GLES yolu full range'i doğru çizmezse limited'e dönülür (tek bayrak).
