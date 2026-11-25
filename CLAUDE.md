# CLAUDE.md — maya_mirror

Android tableti (Lenovo Idea Tab Pro) USB üzerinden Ubuntu 24.04 (X11) laptopa **gerçek genişletilmiş ikinci monitör** olarak bağlayan sistem.

**Tüm mimari kararların tek doğru kaynağı `karar.md`'dir.** Bir karar değişirse önce `karar.md` güncellenir (ilgili K-xx maddesi + gerekçe), sonra kod.

## Mevcut durum
- **Faz 1 tamamlandı:** mimari ve stack kararları (`karar.md`) + oturum planı (`sessions/`).
- **Faz 0 kapandı** (G1–G13). S05 ✅, S06 ✅. **Sıradaki: S07**; S09 paralel yürüyor (worktree `../maya_mirror-s09`, cihaz adımları tablet bekliyor). Güncel durum: `sessions/ilerleme.md`.

## Oturum düzeni (HER PROMPT'TA GEÇERLİ)
- Proje 14 oturumda (+ koşullu S15) yapılır. Oturum prompt'ları `sessions/SNN-*.txt` dosyalarındadır.
- **Her oturumun başında** `sessions/planlama.md` (ana plan, ortak protokol §2, ara yüz sözleşmesi §3) ve `sessions/ilerleme.md` (nerede kaldık) okunur.
- Her oturum sonunda `sessions/ilerleme.md` güncellenir. Karar değişirse `karar.md` §13 Değişiklik Kaydı'na yazılır.
- Oturumun ayrıntılı görev planı `docs/superpowers/plans/YYYY-MM-DD-sNN-<konu>.md` olarak yazılır (superpowers:writing-plans). Uygulama superpowers:subagent-driven-development ile yapılır.
- Prompt hangi oturum olduğunu söylemiyorsa `ilerleme.md`'deki ilk ⏳/🔄 oturum esas alınır.

## Çalışma düzeni (kullanıcı talimatı)
- Ana ajan (Opus) **orkestra şefi**dir. Kullanıcıyla iletişimi kuran ve son çıktıdan sorumlu olan odur.
- **Tüm alt ajanlar `model: sonnet`, `effort: medium` ile çalıştırılır.** İstisna yok.
- Kullanıcıyla Türkçe konuşulur. Belgeler Türkçe yazılır. Kod, tanımlayıcılar ve commit mesajları İngilizce olur.
- Felsefe: **her konuda en performanslı yol**, hedef tam bitmiş bir ürün. "Daha hızlı" iddiaları ölçümle desteklenir (`karar.md` K-22, §5).
- Birbirine bağlı parçalar (encoder ↔ decoder, codec ↔ taşıma ↔ ölçek) bağımsız kararlaştırılmaz.

## Donanım (doğrulandı, ayrıntı `karar.md` §2)
- Laptop:
  - Ryzen 7 8845HS
  - Masaüstünü **AMD 780M** çiziyor (card2, VCN4), RTX 4050 PRIME on-demand modunda boşta
  - Kernel 7.0, GNOME 46 X11, Mesa 25.2.8
  - **Secure Boot açık + lockdown=integrity**: debugfs'e yazılamaz, DKMS modülleri imza ister
- eDP 1920×1080@144, ≈137 PPI. Tablet 2944×1840, ≈273 PPI (tam 2×).
- Tablet: Dimensity 8300 (HEVC/AV1 donanım çözme), USB-C 3.2 Gen1.

## Mimari özeti
```
amdgpu DP-N (zorla bağlı + EDID firmware) → KMS plane FB → dmabuf (kopyasız)
→ VA-API VPP RGB→NV12 → VCN4 HEVC (low-delay P, B=0) → adb reverse TCP (USB 2.0 referans; USB 3 otomatik)
→ NDK AMediaCodec (c2.mtk, low-latency) → AImageReader/AHardwareBuffer → GLES (ölçek+zoom+imleç) → SurfaceView
```
- Varsayılan sanal mod **native 2944×1840**. Ölçekli modlar (2208×1380, 1960×1224, 1472×920 = 2×) GNOME'dan seçilebilir. Tablette gerçek detaylı pinch-zoom var.
- Kareler yalnızca ekran değiştiğinde kodlanır. Boşta host XDamage bekler. Aktifken vblank + FB_ID değişimi kullanılır (G3: Mutter X11 tam ekran hasarı nedeniyle içerik aynı olsa da FB flip'inde kare kodlanır).
- Hız kontrolü host tarafında yapılır (CQP, kare başı QP, P-kare boyut tavanı).
- İmleç video akışında değil, ayrı kanalda gönderilir ve tablette çizilir.
- Tabletten PC'ye **girdi gönderilmez**. Yalnızca kontrol ve telemetri mesajları gider.

## Kesin yasaklar (ürün kodunda)
- CPU piksel kopyası yolları: XShmGetImage, `ximagesrc`, swscale. Bunlar yalnızca `spikes/` içinde kıyas amacıyla kullanılabilir.
- NVENC / dGPU kullanımı.
- debugfs'e bağımlılık, DKMS modülü (evdi yalnızca son çare yedek, kararı `karar.md`'de).
- Ürün kodunda FFmpeg/GStreamer bağımlılığı. Host doğrudan libdrm + libva + xcb kullanır.
- Kodlanmış P-karelerini atmak. Geri basınç kodlamadan önce uygulanır (K-14).

## Dizinler (planlanan; kesin liste `sessions/planlama.md` §3.1)
- `sessions/`: planlama.md, ilerleme.md, S01–S15 oturum prompt'ları
- `protocol/`: paylaşılan `maya_proto.h` (host ve NDK aynı dosyayı kullanır) + `PROTOCOL.md`
- `host/`: C++20, CMake + Ninja (`maya-hostd`, systemd user servisi)
- `host/tools/edid/`: EDID üretici betik ve `.bin`
- `host/packaging/`: udev, systemd, grub, polkit, initramfs
- `android/`: Gradle, Kotlin kabuk + C++ NDK çekirdek, minSdk 34
- `spikes/`: Faz 0 atılacak deneyler. Ürün koduna taşınmaz.
- `docs/olcumler/`: ölçüm sonuçları (her Faz 0 kapısı için bir dosya)

## Faydalı doğrulama komutları
```bash
xrandr --listproviders; xrandr --prop | grep -A1 TearFree
cat /sys/class/drm/card*-DP-*/status   # AMD kartı şu an card2 ama numara değişebilir; kodda sabit yazma
cat /sys/module/drm/parameters/edid_firmware
cvt -r 2944 1840 60
adb devices -l
adb shell getprop ro.product.model
# Faz 0 hızlı kodlama testi (root/CAP_SYS_ADMIN gerekir):
# ffmpeg -device /dev/dri/cardX -f kmsgrab -i - -vf 'hwmap=derive_device=vaapi,scale_vaapi=format=nv12' -c:v hevc_vaapi -bf 0 out.mkv
```

## Kurallar
- Kernel parametresi, `/etc`, `/lib/firmware` veya sysfs değişikliği gibi sistem ayarlarına dokunmadan önce kullanıcıdan onay al. Geri alma adımını yaz. GRUB parametresi geri alma: açılışta `e` ile sil, ya da `/etc/default/grub`'u geri al ve `sudo update-grub` çalıştır.
- Ölçüm sonuçları `docs/olcumler/` altına tarih, komut ve ham sayılarla yazılır.
- Kütüphane ve API soruları için Context7 kullan (libva, libdrm, MediaCodec, NDK).
