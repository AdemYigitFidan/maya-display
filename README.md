# maya_mirror

Lenovo Idea Tab Pro'yu USB kablo ile Ubuntu 24.04 (X11) laptopa **gerçek, genişletilmiş, 60 Hz'lik ikinci monitör** olarak bağlayan sistem.

- Kopyasız yakalama: KMS framebuffer'ı dmabuf olarak alınır ve AMD VCN4 ile VA-API üzerinden HEVC'ye kodlanır.
- Taşıma: `adb reverse` TCP tüneli (USB 3).
- Tablet tarafı: Android NDK, MediaCodec, GLES.

## Belgeler
- [karar.md](karar.md): mimari kararlar (tek doğru kaynak)
- [sessions/planlama.md](sessions/planlama.md): oturum planı ve ara yüz sözleşmesi
- [sessions/ilerleme.md](sessions/ilerleme.md): nerede kaldık
- [CLAUDE.md](CLAUDE.md): ajan rehberi

## Durum
Faz 0 (fizibilite) — S01: sanal ekran testi.

## Host derleme
Gereksinimler: GCC 13, CMake 3.28, Ninja, GoogleTest, libdrm/libva/xcb/libudev geliştirme paketleri.

```bash
cd host
cmake --preset debug && cmake --build --preset debug && ctest --preset debug       # ASan + UBSan
cmake --preset release && cmake --build --preset release && ctest --preset release # -O2
```
Donanım gerektiren testler `hw` etiketini taşır ve varsayılan test presetlerinde dışlanır. Çalıştırmak için `ctest --test-dir host/build/debug -L hw` (şu an yok).
