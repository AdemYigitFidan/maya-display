# maya_mirror — İlerleme Kaydı (ilerleme.md)

> Her oturumun **başında** okunur, **sonunda** güncellenir. "Nerede kaldık" bilgisinin tek kaynağıdır.
> Durum değerleri: ⏳ BEKLİYOR · 🔄 DEVAM EDİYOR · ⏸ REBOOT BEKLİYOR · ✅ TAMAMLANDI · ⛔ BLOKE · ⏭ ATLANDI (koşullu)

## Durum Tablosu

| Oturum | Başlık | Durum | Tarih | Çıkış ölçütleri | Not |
|---|---|---|---|---|---|
| Faz 1 | Mimari kararlar (karar.md) + plan | ✅ | 2026-11-19 | karar.md, CLAUDE.md, sessions/ | Ön oturum |
| S01 | Altyapı + sanal ekran fizibilitesi (G1, G2) | ⏳ | | | |
| S02 | Yakalama/kodlama fizibilitesi (G3, G4, G5, G11, G12, G13) | ⏳ | | | |
| S03 | Tablet fizibilitesi (G6, G8, G9, G10) | ⏳ | | | |
| S04 | Taşıma fizibilitesi (G7) + Faz 0 kapanışı | ⏳ | | | |
| S05 | Protokol + host iskeleti | ⏳ | | | |
| S06 | Host: sanal çıkış + yakalama + kare saati | ⏳ | | | |
| S07 | Host: renk + kodlama + hız kontrolü | ⏳ | | | |
| S08 | Host: taşıma + kontrol + imleç | ⏳ | | | |
| S09 | Android istemci çekirdeği | ⏳ | | | |
| S10 | Uçtan uca entegrasyon + KPI-r1 | ⏳ | | | |
| S11 | Yaşam döngüsü otomasyonu | ⏳ | | | |
| S12 | Büyütme | ⏳ | | | |
| S13 | Sağlamlaştırma + performans + KPI-r2 | ⏳ | | | |
| S14 | Paketleme + belgeler + v1.0.0 | ⏳ | | | |
| S15 | (Koşullu) Opsiyonel iyileştirmeler | ⏳ | | | S04'te karar verilir |

## Kalıcı Bilgiler (oturumlar doldurur)

| Anahtar | Değer | Hangi oturum yazdı |
|---|---|---|
| AMD DRM kartı (şu anki numara) | card2 (Faz 1 gözlemi; kodda dinamik bulunur) | Faz 1 |
| Seçilen sanal konnektör (DRM adı / xrandr adı) | — | S01 |
| Sanal çıkış etkinleştirme yolu (çalışma zamanı / açılış) | — | S01 |
| Eklenen kernel parametreleri ve geri alma | — | S01 |
| Scanout FB formatı / modifier | — | S02 |
| VA import yolu (DRM_PRIME_2 / EGL) | — | S02 |
| SPS yolu (packed / rewrite) | — | S02 |
| Hız kontrolü yolu (CQP / VBR) | — | S02 |
| Tablet modeli / Android sürümü / SoC | Lenovo Idea Tab Pro / ? / Dimensity 8300 | Faz 1, S03 |
| Tablet HEVC çözücü adı | — | S03 |
| Codec (HEVC / AV1) | HEVC (geçici) | S03 |
| Renk aralığı | limited (geçici) | S03 |
| Panel modu (120 / 60 Hz) | — | S03 |
| Taşıma (adb / AOA) | adb (geçici) | S04 |
| Android SDK / NDK / AGP sürümleri | — | S03 |
| Kurulan apt paketleri | — | Her oturum |

## Oturum Kayıtları

<!-- Her oturum sonunda aşağıdaki şablonu kopyalayıp doldurun. En yeni kayıt en üste. -->

<!--
### SNN — <başlık> — <tarih> — <durum>
**Yapılanlar:**
-
**Kanıt (komut → sonuç):**
-
**Ölçüm özetleri:** (docs/olcumler/… bağlantıları)
-
**karar.md değişiklikleri:** (K-xx, §13 satırı)
-
**Yapılamayanlar / nedenleri:**
-
**Açık sorunlar / riskler:**
-
**Sistemde bırakılan değişiklikler + geri alma:**
-
**Bir sonraki oturuma notlar:**
-
-->

### Faz 1 — Mimari kararlar ve plan — 2026-11-19 — ✅
**Yapılanlar:**
- Laptop donanım keşfi yapıldı. Araştırma ve doğrulama ajanları çalıştırıldı.
- karar.md (K-01…K-23, G1–G13) yazıldı. Uygulayıcı kontrolü ve çelişki denetimi yapıldı, düzeltmeler §13'te.
- CLAUDE.md yazıldı.
- sessions/planlama.md, ilerleme.md, S01–S15 oturum dosyaları yazıldı.

**Sistemde bırakılan değişiklikler:** Yok. Yalnızca okuma komutları çalıştırıldı.

**Bir sonraki oturuma notlar:**
- Proje henüz git deposu değil (S01'de `git init`).
- Eksik araçlar: `edid-decode`, `drm_info`/`modetest`, Android SDK/NDK, `libva-dev`, xcb `-dev` paketleri.
- Secure Boot açık, lockdown=integrity. debugfs'e yazılamaz.
