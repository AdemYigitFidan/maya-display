# maya_mirror — Mimari Karar Belgesi (karar.md)

> **Durum:** Faz 1 (mimari + stack kararları) — kod yok.
> **Tarih:** 2026-11-19
> **Hazırlayan:** Opus 5.5 (orkestra şefi) + Sonnet 5.5 araştırma ajanları (effort: medium)
> **Hedef cihazlar:** Ubuntu 24.04 laptop (X11) ⇄ USB ⇄ Lenovo Idea Tab Pro

Bu belge, projenin her parçası için verilen kararları, gerekçelerini, elenen alternatifleri ve her kararın doğrulama durumunu içerir. Kararlar birbirinden bağımsız verilmedi. Örneğin codec seçimi, encoder donanımı, tablet çözücüsü, USB bant genişliği ve büyütme modu birlikte değerlendirildi.

Doğrulama etiketleri:
- **[DOĞRULANDI]**: Birincil kaynaktan (kernel kaynak kodu, üretici sayfası, proje kaynak kodu) ya da laptop üzerinde komutla doğrulandı.
- **[ÖLÇÜLECEK: SNN]**: Faz 0 (S01–S04) sonrası hâlâ açık olan ve belirtilen oturumda ölçülecek doğrulama. Faz 0'ın kendi testleri S04'te kapandı (§6 Sonuç sütunu). Hepsi [DOĞRULANDI] ya da [YEDEK SEÇİLDİ] oldu.
- **[KARARIM]**: Kullanıcının açıkça belirtmediği, benim verdiğim varsayılan. Kullanıcı değiştirebilir.

---

## 0. Tek Paragraf Özet

AMD 780M iGPU'nun boşta duran bir DisplayPort konnektörü, tabletin özel EDID'i ile kernel seviyesinde "bağlı" gösterilir. Böylece X11/GNOME onu gerçek bir donanım monitörü olarak görür. Bu monitörün tarama (scanout) framebuffer'ı KMS üzerinden **dmabuf olarak kopyasız** alınır. Aynı GPU'nun video motoru (**VCN 4.0, VA-API**) GPU üzerinde RGB→NV12 dönüşümünü yapar ve **HEVC** olarak kodlar. CPU görüntü pikseline hiç dokunmaz, NVIDIA dGPU uyumaya devam eder. Kodlanmış kareler **USB 3 üzerinden `adb reverse` TCP tüneli** ile tablete gider. Tablette **Kotlin kabuk + C++ (NDK) çekirdek** uygulaması kareleri **MediaTek donanım HEVC çözücüsü** ile düşük gecikme modunda açar. Çözülen görüntü kopyasız olarak GPU dokusuna alınır, tek bir GLES geçişinde ölçeklenir (büyütme), imleç çizilir ve tam ekran gösterilir. Kareler FB flip olduğunda gönderilir (Mutter tam ekran hasarı nedeniyle içerik aynı olabilir, G3). Varsayılan çalışma modu tabletin **native çözünürlüğü olan 2944×1840@60**'tır. Büyütme için GNOME'dan seçilebilen ölçekli modlar ve tablette gerçek detay gösteren bir büyüteç vardır. Hedef 60 fps ve uçtan uca (DP-N vblank → tablet swap) p50 < 30 ms gecikmedir (§5).

---

## 1. Amaç, Kapsam, Hedefler

### 1.1 Amaç
Android tableti USB kablo ile bağlanan **gerçek bir genişletilmiş ikinci monitör** olarak kullanmak. İşletim sistemi onu takılı bir donanım monitörü gibi görmeli: GNOME Ayarlar > Ekranlar'da görünmeli, pencereler ve paneller oraya taşınabilmeli.

### 1.2 Hedefler (kullanıcıdan)
- 60 Hz.
- Tablet çözünürlüğüne uygun çalışma (2944×1840, 16:10).
- Görünürlük önemli, bu yüzden **büyütme fonksiyonu** gerekli.
- İlk final çıktı **USB ile çalışan** bir sistem.
- CPU'yu boğmayan, donanım hızlandırmalı yakalama ve kodlama.
- Düşük gecikmeli kablolu iletim.
- Android'de donanım çözücü ile tam ekran çizim.

### 1.3 Hedef dışı (kullanıcıdan)
- Tabletten laptopa **dokunmatik/girdi geri bildirimi yok**. Not: Bu belgede tabletten hosta küçük **kontrol/telemetri** mesajları (IDR isteği, istatistik) gönderilir. Bunlar fare veya klavye girdisi değildir.
- Bu fazda kod yok.

### 1.4 Anti-hedefler (teknik olarak çalışsa bile başarısızlık sayılacak durumlar) [KARARIM]
- Piksel başına CPU kopyası olan bir yol (XShmGetImage, ximagesrc, CPU swscale) ürün koduna girerse.
- NVIDIA dGPU'yu sürekli uyanık tutup pili tüketen bir çözüm.
- Bulanık ya da renk saçaklı metin, yani okunabilirlik hedefinin kaybı.
- Ekran durağanken bile sürekli 60 fps kodlayıp USB'yi ve pili meşgul etmek.
- Tablet çıkarıldığında pencerelerin görünmez bir monitörde kalması.

---

## 2. Donanım Gerçekleri (bu oturumda laptopta doğrulandı)

| Bileşen | Değer | Kaynak |
|---|---|---|
| CPU | AMD Ryzen 7 8845HS | `lscpu` |
| Masaüstünü çizen GPU | **AMD Radeon 780M (Phoenix, RDNA3, VCN 4.0)**, `/dev/dri/card2` | `xrandr --listproviders`, `glxinfo` |
| dGPU | NVIDIA RTX 4050 Laptop, sürücü 580 open, **PRIME on-demand** (boşta) | `nvidia-smi`, `prime-select` |
| Kernel | 7.0.0-43-generic | `uname -r` |
| Oturum | X11, GNOME Shell 46.0, Xorg 21.1.12, amdgpu DDX 23.0.0 | `XDG_SESSION_TYPE`, `dpkg` |
| Laptop ekranı | eDP 1920×1080 @144/60 Hz, 16.1", **≈136.8 PPI** | `xrandr` |
| Boş konnektörler | AMD: **DP-1…DP-5** (xrandr adı: `DisplayPort-0…4`), Writeback-1. NVIDIA: HDMI-A-1 | `/sys/class/drm` |
| TearFree | amdgpu DDX'te **çıkış başına özellik** (`off/on/auto`), şu an `auto` | `xrandr --prop` |
| Mesa / libva / libdrm | Mesa **25.2.8** (radeonsi + VA), libdrm 2.4.125 | `dpkg` |
| FFmpeg / GStreamer | 6.1.1 (h264/hevc/av1 `_vaapi` ve `_nvenc`) / 1.24.2 (va, nvcodec) | `ffmpeg -encoders`, `gst-inspect` |
| Güvenlik | **Secure Boot AÇIK**, kernel lockdown = **integrity** | `mokutil`, `/sys/kernel/security/lockdown` |
| USB | 10 Gbps xHCI kök hub'ları mevcut | `lsusb -t` |
| Tablet | **Lenovo Idea Tab Pro**: 12.7", 2944×1840, **≈273.4 PPI**, **MediaTek Dimensity 8300**, **USB-C 3.2 Gen 1 (5 Gbps)**, panel 144 Hz'e kadar | Kullanıcı + Lenovo PSREF [DOĞRULANDI] |

**Kritik oran:** Tablet PPI / laptop PPI = 273.4 / 136.8 ≈ **2.0**. Tablette 1:1 gösterilen bir arayüz, laptoptakinin fiziksel olarak tam yarısı boyutunda görünür. Büyütme kararı (K-03) bu orana dayanır.

**Dimensity 8300 çözücüsü:** MediaTek ürün sayfasına göre H.264, HEVC, VP9 ve **4K AV1** donanım çözme destekleniyor [DOĞRULANDI]. 2944×1840@60 saniyede 325 MP eder, bu da 4K60'tan (498 MP/s) düşüktür. Cihazda ölçüldü [DOĞRULANDI, G6]: Android 16 (API 36), `mt6897`/MT8792. HEVC, AV1 ve H.264 için 4 modun hepsi 60 fps donanımda çözülüyor. Ayrı düşük gecikmeli bileşenler var: `c2.mtk.{hevc,av1,avc}.decoder.lowlatency`.

---

## 3. Uçtan Uca Pipeline

```
┌──────────────────────────── LAPTOP (Ubuntu 24.04, X11) ─────────────────────────────┐
│                                                                                      │
│  GNOME/Mutter ──► Xorg + amdgpu DDX ──► [TearFree: çıkış başına scanout buffer'ları] │
│                                              │                                       │
│          amdgpu_dm: DP-N "zorla bağlı" + emüle sink + maya EDID (K-01, K-02)         │
│          gerçek CRTC, gerçek 60 Hz vblank                                            │
│                                              │                                       │
│  maya-hostd (C++20)                          ▼                                       │
│   ├─ Kare saati: DP-N CRTC vblank ─► plane FB_ID değişti mi? (K-05)                  │
│   ├─ Yakalama: drmModeGetFB2 ─► PRIME dmabuf (fb_id başına önbellek) (K-04)          │
│   ├─ VA-API import (DRM_PRIME_2, modifier'lı) ─► VPP: RGB→NV12, BT.709 (K-07)        │
│   ├─ VCN4 HEVC encode: low-delay P, B=0, host RC (CQP kare başı QP)+tavan (K-08…K-10)│
│   ├─ İmleç: XFixes şekil + konum ─► ayrı kontrol kanalı (K-06)                       │
│   └─ Gönderici: tek uçuşta kare, geri basınç (K-14)                                  │
│                    │ video TCP            │ kontrol/imleç TCP                        │
│                    └────── adb server (localhost:5037) ── USB 2.0 (referans; 3.x otomatik)┼──┐
└──────────────────────────────────────────────────────────────────────────────────────┘  │
                                                                                          │
┌──────────────────────────── TABLET (Idea Tab Pro, Android 16 ) ────────────────────────┐ │
│  adbd ── `adb reverse` ── localhost soketleri (K-12, K-13) ◄───────────────────────────┼─┘
│                    │                                                                   │
│  maya-client (Kotlin kabuk + C++ NDK çekirdek) (K-15)                                  │
│   ├─ Ağ iş parçacığı: başlık+AU okuma, havuzlanmış buffer                              │
│   ├─ AMediaCodec HEVC (c2.mtk.*): low-latency, vdec-lowlatency, priority 0 (K-16)      │
│   ├─ Çıktı ─► AImageReader (PRIVATE, GPU_SAMPLED) ─► AHardwareBuffer ─► EGLImage        │
│   ├─ GLES tek geçiş: ölçek filtresi + zoom/pan + imleç sprite'ı (K-17, K-19)           │
│   └─ SurfaceView EGL yüzeyi ─► SurfaceFlinger/HWC ─► panel (120 Hz tercih) (K-18)      │
└────────────────────────────────────────────────────────────────────────────────────────┘
```

### 3.1 Bir karenin yolculuğu
1. Bir uygulama, sanal monitördeki bir pencereyi değiştirir. Mutter compositor'ü kompozisyonu yapar ve X ekranına yazar.
2. DP-N çıkışında TearFree açık olduğu için amdgpu DDX hasarlı bölgeyi o çıkışa ait arka buffer'a kopyalar ve **vblank'te page-flip** yapar.
3. `maya-hostd` boşta durumda XDamage olayını bekler (vblank uyanışı yok). Hasar gelince aktif duruma geçer ve DP-N CRTC'nin vblank olaylarında uyanır. Birincil plane'in `FB_ID`'si değişmişse yeni bir kare var demektir (K-05; G3: Mutter X11'de içerik aynı olabilir, yine de kodlanır).
4. FB önbellekte yoksa `drmModeGetFB2` ve `drmPrimeHandleToFD` ile dmabuf alınır ve VA yüzeyi olarak bir kez içe aktarılır. TearFree az sayıda (tipik olarak 2, G3'te ölçülür) buffer döndürdüğü için kalıcı durumda sıfır tahsis olur.
5. VA-VPP, GPU üzerinde RGB'yi NV12'ye çevirir. VCN4 bu yüzeyi HEVC olarak kodlar. Çıktı bitstream'i küçük olduğu için CPU'ya iner.
6. Kare, 24 baytlık başlıkla video soketine yazılır. adb server bunu USB bulk üzerinden adbd'ye, adbd de uygulamanın localhost soketine iletir.
7. Tablette ağ iş parçacığı access unit'i (AU) okur ve MediaCodec giriş buffer'ına koyar.
8. Çözücü çıktıyı AImageReader'a verir. Render iş parçacığı en son görüntüyü alır, EGLImage üzerinden örnekler, ölçekler, imleci çizer ve swap eder.
9. SurfaceFlinger bir sonraki panel vblank'inde gösterir.

### 3.2 Gecikme bütçesi [DOĞRULANDI: G5/G6/G7 ölçümleri, USB 2.0 bağlantı; uçtan uca toplam S10'da ölçülür]

| Aşama | Native 2944×1840 | 2x mod 1472×920 |
|---|---|---|
| Mutter + DDX flip (X tarafı, mevcut sistem gecikmesi; **toplama ve KPI'ya dahil değil**) | 0–16.7 ms (vblank hizası) | aynı |
| vblank → yakalama başlangıcı | < 0.5 ms | < 0.5 ms |
| VPP + HEVC encode (VCN4) — **ölçüldü (G5; S07 ölçümü: MIN_SCLK boost ile native p95 3.78 ms, boost yokken 9.26 ms, 1472×920 p95 1.34 ms):** VCN saati yüksekken / varsayılan DPM'de, p50 | **3.8 (S07: 3.68) / 9.1 (S07: 8.86) ms** | **1.3 (S07: 1.26) / 2.8 ms** |
| USB transfer — **ölçüldü (G7), USB 2.0 adb, 24.7 MB/s:** tipik P-kare (≈12 KB) / USB2 P-kare tavanı (96 KB) | **≈1.3 / ≈4.9 ms** | **≈1 / ≈2.8 ms** |
| HEVC decode (Dimensity 8300) — **ölçüldü (G6)**, cfg2, p50 / p95 | **≈10 / 13 ms** | **≈7 / 10 ms** |
| Çözülmüş kare → `eglSwapBuffers` dönüşü (**KPI ölçüm sonu**) [DOĞRULANDI: S09, `render_us`; decoder→render iş parçacığı geçişi dahil] — p50 / p95, kısa koşu ↔ 60 s koşu | **1.2–3.5 / 2.4–6.3 ms** | (ölçülmedi, ≤ native) |
| SurfaceFlinger + panel vblank (120 Hz) (**KPI dışı**, ekrana çıkış) | 1–8 ms | 1–8 ms |
| **KPI kapsamı (DP-N vblank → swap), ölçülen aşamalardan, p50 (VCN saati yüksek / varsayılan)** | **≈19 / 24 ms** (p95 tahmini ≈30 / 35; S09 60 s değerleriyle güncellendi, eski tahmin ≈17 / 22) | **≈11 / 13 ms** |
| **Camdan cama tahmini (KPI + SF/panel, Mutter hariç)** | **≈19–30 ms** | **≈13–21 ms** |

Hedef KPI'lar Bölüm 5'te.

---

## 4. Kararlar

### K-01 Sanal ekran (virtual output)

**Karar:** AMD 780M'nin boş bir DP konnektörü (`DP-N`), kernel DRM seviyesinde **zorla bağlı** yapılır. EDID **firmware olarak** (`/lib/firmware/edid/maya-ideatabpro.bin`) yüklenir. amdgpu_dm, fiziksel sink yokken **emüle bir sink** oluşturur ve gerçek bir CRTC/timing generator çalıştırır. X amdgpu DDX bu çıkışı bağlı bir monitör olarak görür, GNOME de onu gerçek monitör gibi yönetir.

**Mekanizma (S01/G1 ile kesinleşti, [DOĞRULANDI]):**
- **Seçilen konnektör: `DP-5`** (DRM adı). xrandr adı `DisplayPort-4`, bu açılışta CRTC 368 (index 1). Gerekçe G2'de.
- **EDID yükleme (çalışma zamanı, Yol A):** `/lib/firmware/edid/maya-ideatabpro.bin` + `/sys/module/drm/parameters/edid_firmware = "DP-5:edid/maya-ideatabpro.bin"`. GRUB, initramfs veya `video=` parametresi **gerekmez**.
- **Kalıcılık:** parametre reboot'ta sıfırlanır.
  - Önerilen: açılışta root yetkili tek seferlik `maya-edid.service` parametreyi yazar.
  - Alternatif: GRUB drop-in ile `drm.edid_firmware=` + initramfs hook.
  - Kesin seçim S11'de yapılır, paketleme S14'te.
- **Aç:** `echo on > /sys/class/drm/cardX-DP-5/status`. Kart numarası sabit yazılmaz; `maya-hostd` AMD kartını vendor `0x1002` ile bulur.
- **Aç/kapat sırası [GÜNCELLENDİ 2026-12-13, S08 ölçümleri]:**
  - **Aç:**
    1. `status=on` yazılır.
    2. **Tek** RandR yeniden yoklaması (`GetScreenResources`, ~2 s) yapılır. sysfs yazımı X/Mutter'a kendiliğinden bildirilmiyor.
    3. Mutter'ın monitörü listelemesi D-Bus `GetCurrentState` ile beklenir.
    4. Mutter monitörü kendisi açmadıysa **`org.gnome.Mutter.DisplayConfig.ApplyMonitorsConfig`** (method 1, geçici) ile eDP'nin sağına açılır. Mutter monitörü her zaman kendiliğinden açmıyor; arkasından yapılan RandR değişikliği ise etkisiz kalıp (dpms=Off) Mutter'ın mantıksal monitör durumunu bozuyor.
    5. Bekleme döngülerinde yalnızca yoklamasız sorgular kullanılır (`GetScreenResourcesCurrent`, `drmModeGetConnectorCurrent`).
  - **Kapat:**
    1. Mutter config'inden çıkarılır (D-Bus; Mutter yoksa RandR off).
    2. CRTC'nin kapanması beklenir.
    3. `status=off` yazılır.
    4. Tek yoklama yapılır.
  - **İki açılış arasında en az 5 s bekleme zorunludur.** Bekleme olmadan art arda aç/kapa yapmak GNOME Shell'in çizimi bırakmasına yol açtı (2026-12-13 olayı).
  - **vblank:** Modeset sırasında CRTC'nin vblank sayacı sıçrıyor. O sırada verilmiş istek hiç teslim edilmiyor. 50 ms'de (3 kare) gelmeyen istek bırakılıp yeniden verilir (FrameLoop bekçisi ve settle). Hiç olay gelmeden toplam ~1 s kaybedilirse döngü hata verir. Kararlı durumda da kaybolan olaylar görüldü; kök neden S10'da araştırılacak. Bu şekilde vblank, açılıştan ~0,4 s sonra kullanılabilir.
  - **Başarısız akıştan sonra geri çekilme:** Bir sonraki açılış 5, 10, 20, 40, sonra 60 s ertelenir; 30 s ve üstü süren bir akış sayaçları sıfırlar. Bu, host tarafı hatalarda (enable, settle, build, yeniden başlatma hakkı biten yakalama döngüsü) ilk hatadan itibaren uygulanır. İstemcinin kapattığı bağlantı (BYE veya soket kapanması) hata sayılmaz ve yalnızca 5 s çıkış beklemesine tabidir; çöküp yeniden bağlanan istemciye karşı 30 s'den kısa 4. ardışık akıştan itibaren aynı artan gecikme uygulanır. Tablet kendiliğinden yeniden bağlandığı için kalıcı bir hata aksi halde çıkışı sınırsız açıp kapatırdı.
  - Ayrıntı: [S08 bulguları](docs/olcumler/S08-hw-bulgular.md).
- **Kapat (G1, ilk sürüm):** önce RandR `--off`, sonra `echo off > …/status`. **`detect` KULLANILMAZ:** amdgpu emüle sink'i tuttuğu için `detect` sonrası konnektör `connected` kalıyor (G1'de 5/5 ölçüldü). `off` ile gerçekten disconnected oluyor, Mutter monitörü kaldırıyor (5/5).
- **Yedek yol (gerek kalmadı):** `video=DP-N:e` açılış zorlaması + RandR on/off.
- **Fiziksel port notu:** Laptopta tek USB-C (DP alt-mode) var. DP-1…5'ten en fazla biri fiziksel, hangisi olduğu kesinleştirilemedi. Kullanıcı ileride USB-C'ye gerçek monitör takarsa ve bu DP-5 ise `hostd.conf: connector=` değiştirilir.

**Gerekçe:**
- Gerçek CRTC olduğu için gerçek 60 Hz vblank ve page-flip olayları var. Kare zamanlaması bu olaylardan doğal olarak çıkar (K-05).
- Ek kopya yok. Tarama buffer'ı zaten AMD VRAM'de ve encoder de aynı GPU'da (K-04, K-08).
- GNOME açısından tamamen gerçek bir monitör. Ekranlar ayarında görünür ve konum, çözünürlük, birincil ekran seçimi standart arayüzden yapılır.
- DKMS modülü gerekmez. Secure Boot altında modül imzalama (MOK) derdi yok.

**Doğrulama:**
- `amdgpu_dm_emulated_link_detect()` zorlanmış ve bağlantısız DP için `SIGNAL_TYPE_VIRTUAL` sink oluşturuyor [DOĞRULANDI, `amdgpu_dm.c`].
- sysfs `status` yazımı `DRM_FORCE_ON` yapıp `fill_modes` çağırıyor [DOĞRULANDI, `drm_sysfs.c status_store()`].
- `edid_firmware` parametresi çalışma zamanında yazılabilir (0644) ve her EDID okumasında yeniden değerlendiriliyor [DOĞRULANDI, `drm_edid_load.c`].
- Firmware yüklemede lockdown kontrolü yok [DOĞRULANDI, `firmware_loader/main.c`].
- Emüle sink çalışma zamanında `status=on` ile oluşuyor. GNOME monitörü gerçek ikinci ekran olarak gösteriyor ("MMR 13""). vblank 2944×1840'ta 16.712 ms (std 0.003 ms, 600 karede 0 kayıp) [DOĞRULANDI, G1].
- Sanal sinyalin pixel-clock'u nominalden sistematik olarak −%0.19 düşük: 59.95 → 59.84 Hz, 59.85 → 59.74 Hz. Kararlı. Kare saati vblank'ten türetildiği için etkisi yok [DOĞRULANDI, G1].
- Topluluk kullanımı: `video=…:e` + `drm.edid_firmware` ile Sunshine için başsız sanal ekran rehberleri mevcut [DOĞRULANDI, topluluk raporu].

**Elenen alternatifler:**

| Alternatif | Neden elendi |
|---|---|
| debugfs `edid_override` | Lockdown=integrity altında debugfs'e yazma `-EPERM` döner [DOĞRULANDI, `fs/debugfs/file.c`]. |
| `xserver-xorg-video-dummy` | Ayrı bir X sürücüsü. Gerçek amdgpu ekranıyla aynı X ekranında yaşayamaz ve hızlandırmayı kaybettirir. |
| `xrandr --setmonitor` | Mutter layout için RandR 1.5 sanal monitörlerini dikkate almaz. "Gerçek monitör" şartını sağlamaz. |
| evdi (DisplayLink) | DKMS + Secure Boot MOK imzası gerekiyor, kernel 7.0 uyumu belirsiz. Ayrıca CPU tarafı buffer (kopya) ve zamanlayıcı ile üretilen sahte vblank. **Son çare yedek** olarak kalır. |
| vkms | Gerçek tarama yok. PRIME sink yolu ve ekstra kopya gerektirir. Sadece test amaçlı. |
| NVIDIA HDMI-1-0 + CustomEDID | Ters PRIME ile AMD→NVIDIA kopyası, dGPU sürekli uyanık, GDM/Mutter ile kırılgan. |

---

### K-02 EDID ve ekran modları

**Karar:** 256 baytlık EDID (temel blok + CTA-861 uzantısı) bir Python betiği ile üretilir ve `edid-decode` ile doğrulanır. Fiziksel boyut 274×171 mm, isim `MAYA-IDEATAB`. Modlar:

| Mod | Ölçek (fiziksel boyut eşleşmesi) | Piksel hızı | CVT-RB timing | Not |
|---|---|---|---|---|
| **2944×1840 @60** | **1.00× (native, en keskin)** | 325.0 MP/s | 352.25 MHz, `2944 2992 3024 3104 / 1840 1843 1849 1893` | **Varsayılan (tercih edilen) mod**: kullanıcının "tablet çözünürlüğüne uygun çalışmalı" şartı |
| 2208×1380 @60 | ≈1.33× | 182.8 MP/s | 201.50 MHz, `2208 2256 2288 2368 / 1380 1383 1389 1420` | Hafif büyütme |
| 1960×1224 @60 | ≈1.50× | 143.9 MP/s | 160.00 MHz, `1960 2008 2040 2120 / 1224 1227 1237 1259` | Orta büyütme |
| 1472×920 @60 | 2.00×, laptop ile birebir aynı fiziksel boyut | 81.3 MP/s | 92.50 MHz, `1472 1520 1552 1632 / 920 923 929 947` | En büyük yazı, en düşük yük |

- Timing'ler `cvt -r` ile bu laptopta hesaplandı [DOĞRULANDI].
- 352 MHz değeri DP HBR2 ×4 sınırının çok altında. Sanal sink'te 4 mod ve 640×480 sorunsuz kabul edildi [DOĞRULANDI, G1].
- CTA-861 uyumluluğu için EDID'e zorunlu 640×480@60 (established timing) ve VCDB eklendi. Range Limits yatayı 30–120 kHz. Üretici kodu **`MMR`** (kayıtlı olmayan PNP ID; `MYA` "Monydata"ya kayıtlıydı). `edid-decode --check` PASS [DOĞRULANDI, G1].
- Temel blokta: DTD#1 = tercih edilen native mod, DTD#2 = 2208×1380, Range Limits (56–61 Hz dikey, ≥360 MHz), Monitor Name. Kalan iki mod CTA uzantısındaki DTD'lerdedir. Dijital giriş biti ve 8 bpc ayarlanır.

**Kullanıcı geri bildirimi (2026-11-26, S09):** Native 2944×1840 akışı 12.7" tablette ilk kez uçtan uca görüldü. Görüntü kalitesi ve akıcılık çok iyi. Ancak GNOME ölçeği %100'de yazı rahat okunamayacak kadar küçük, %200'de (efektif 1472×920) fazla büyük. Kullanıcı önce ≈%150 dedi, aynı gün netleştirdi: **%150 de fazla, hedef ≈%125–133** (güncelleme 2026-11-26).

**Açık konu, S12'de ölçümle karar:** Varsayılan mod seçimi (native mi, ölçekli mi) yeniden değerlendirilecek. Aşağıdaki karar şimdilik geçerli, değiştirilmedi. Adaylar:
- (a) **2208×1380 (≈1.33×, %133) varsayılan:** EDID'de zaten var. Native'e göre ≈%56 piksel kodlanır (gecikme ve bant düşer), tablette Catmull-Rom ile büyütülür. Maliyet: native'e göre biraz daha yumuşak yazı.
- (b) **Yeni mod 2352×1472 (≈1.25×, %125):** EDID'e eklenir (`gen_edid.py`). CVT-RB `228.00 MHz, 2352 2400 2432 2512 / 1472 1475 1485 1514` (`cvt -r 2352 1472 60`). 2352 ve 1472 16'nın katı, kodlanan boyut 2368×1472. Native'e göre ≈%64 piksel.
- 1960×1224 (≈1.5×) kullanıcı için fazla büyük; aday değil, mod listesinde kalır.
- (c) **Native kalır, GNOME yazı ölçeği kullanılır:** global olduğu için laptop eDP'yi de büyütür. Yalnızca kullanıcının tercihi olursa.
- (d) Elenen X11 kesirli ölçek yolu yalnızca (a)/(b) fazla yumuşak bulunursa yeniden bakılır.
- S12 A/B testi en az native, 2208×1380 ve 2352×1472 ile yapılır.

Seçim ölçütleri: okunabilirlik (gerçek masaüstü metninde kullanıcı yargısı), keskinlik, gecikme/bant (K-22 ölçümleri), USB 2.0 referans bağlantı. Sonuç K-02/K-03 ve §13'e yazılır.

**Gerekçe:** Büyütme, GNOME'un kendi "Çözünürlük" menüsünden seçilen bir mod olur (K-03). Ek bir araç gerekmez ve her mod gerçek bir RandR modudur.

---

### K-03 Büyütme / ölçek stratejisi (okunabilirlik)

**Karar [KARARIM, kullanıcı "tabletin çözünürlüğüne uygun çalışmalı, görünürlük için büyütme gerekli" dedi ama büyütmenin biçimini belirtmedi]:** Varsayılan mod **native 2944×1840**. Bunun üzerine iki katmanlı büyütme:

1. **Sistem tarafında kalıcı ölçek (A):** Kullanıcı yazıları kalıcı olarak büyütmek isterse, sanal monitörün **mantıksal çözünürlüğünü** K-02'deki ölçekli modlardan biri olarak GNOME Ekranlar ayarından seçer. 1472×920 (tam 2×) laptop ile birebir aynı fiziksel boyutu verir. Host seçilen çözünürlükte yakalar ve kodlar. Tablet görüntüyü panele **GPU'da** büyütür:
   - Tam 2× modunda **tamsayı en-yakın-komşu** (nearest) filtresi kullanılır. Her piksel 2×2 olarak çoğaltılır ve görünüm laptop ekranıyla birebir aynı keskinlikte olur, bulanıklık olmaz.
   - Kesirli modlarda (1.33× ve 1.5×) **Catmull-Rom/bicubic** ve hafif keskinleştirme kullanılır.
   - Native modda filtre uygulanmaz (1:1).
2. **Tablet tarafında anlık büyüteç (B):** Tablette **yerel pinch-zoom/pan** (K-19). Dokunma PC'ye gönderilmez, sadece görüntüleme dönüşümüdür. Ayrıca **"imleci takip et"** modu: büyütülmüş görünüm, PC imlecinin konumuna göre otomatik kayar.
   - Native modda 1× zoom panelle 1:1'dir. Zoom > 1'de her durumda enterpolasyon vardır (Z× zoomda panel pikseli başına 1/Z kaynak pikseli). Ancak native kaynak, aynı zoom düzeyinde 1472×920 moduna göre her eksende 2× daha fazla gerçek ayrıntı taşır. Bu yüzden zoom'da metin ölçekli modlardan belirgin şekilde daha keskindir.
   - Ölçekli modlarda X'in framebuffer'ı zaten düşük çözünürlüklü olduğu için büyüteç yalnızca pikselleri büyütür, ek detay yoktur. Bu fizik gereği böyledir ve host işbirliği ile çözülemez. Kullanıcıya ayarlar ekranında açıklanır.

**Gerekçe:**
- GNOME 46 X11 monitör başına ölçek desteklemiyor. Ubuntu'nun deneysel `x11-randr-fractional-scaling` özelliği, düşük PPI'lı ekranı (laptop) süper-örnekleme ile render ettirir. Bu, 144 Hz laptop ekranında iGPU'ya yaklaşık 4× piksel yükü ve laptopta bulanıklık demek, yani **elendi**.
- Global 2× ölçek + laptopa `xrandr --scale 2x2` da aynı sebeple elendi.
- Native mod + `xrandr --scale 0.5` (X tarafında büyütme), 1472×920 ile aynı görüntüyü 4× piksel kodlayarak üretir. Bilgi kazancı olmadan VCN, USB ve çözücü yükünü 4× artırır, **elendi**.
- Native varsayılan, kullanıcının "tablet çözünürlüğüne uygun" şartını birebir karşılar ve büyütecin gerçek detay göstermesini sağlar. Dimensity 8300 ve VCN4 bu yükü bütçe içinde taşır (§3.2, G5/G6).
- 2× modda kodlanan piksel sayısı native'in 1/4'üdür. Bu en düşük gecikme, en düşük bant genişliği ve tamsayı ölçekte sıfır bulanıklık demek. Pencereler iki ekran arasında aynı fiziksel boyutta kayar. Kalıcı büyük yazı isteyen için en iyi seçenek budur.
- Modlar arasında GNOME ayarından tek tıkla geçilir. Pipeline mod değişikliğini otomatik olarak yeniden yapılandırır (K-13 CONFIG mesajı). Varsayılanı değiştirmek EDID'de DTD#1'i değiştirmekten ibarettir.
- G6, native 60 Hz çözmeyi desteklemezse varsayılan 2208×1380'e iner.

---

### K-04 Görüntü yakalama (capture)

**Karar:** **KMS plane framebuffer yakalama.** DP-N CRTC'sinin birincil plane'i için `drmModeGetPlane` alınır, ardından `drmModeGetFB2` ile handle, format ve **modifier** okunur. `drmPrimeHandleToFD` ile **dmabuf** alınır. dmabuf'lar `fb_id` başına önbelleğe alınır ve her biri VA'ya yalnızca bir kez içe aktarılır.

**Ön koşullar:**
- DP-N çıkışında **TearFree = on** (`xrandr --output DisplayPort-(N-1) --set TearFree on`). Böylece çıkış başına, mod boyutunda, çoklu (tipik olarak 2) scanout buffer'ı oluşur. Kırpma gerekmez ve okunan buffer flip ile değiştiği için yırtılma (tearing) olmaz. TearFree yalnızca sanal çıkışta açılır, laptop eDP'ye dokunulmaz.
- `CAP_SYS_ADMIN` gerekir, çünkü GetFB2 handle'ları yalnızca master veya admin'e verilir. Bkz. K-21.
- Plane'in `SRC_X/Y/W/H` özellikleri her zaman okunur. TearFree herhangi bir sebeple kapalıysa paylaşılan büyük FB'den kırpma yapılır (güvenlik ağı).

**Gerekçe:** Piksel başına sıfır CPU işi ve sıfır kopya. Okunan şey, ekrana zaten taranan buffer'ın kendisidir.

**S02 sonucu [DOĞRULANDI, G3/G4]:** TearFree on iken çıkışa özel FB = mod boyutu, **tek düzlem, DCC'siz** GFX11 tiled (`0x0200000010401b04`), 2 buffer dönüyor. **VA DRM_PRIME_2 ile doğrudan import çalışıyor** (VADRMPRIMESurfaceDescriptor.fourcc = VA fourcc `BGRX`, layer drm_format = `XR24`; `VASurfaceAttribPixelFormat` verilir). EGL yedeği **gerekmiyor**. TearFree off/auto'da FB eDP ile ortak 4864×1840 ve 3 düzlemli DCC olur; bu yol desteklenmez, TearFree on zorunludur.

**Yedek (kullanılmadı):** Scanout buffer'ı DCC veya özel bir modifier taşıyorsa ve Mesa VA bunu içe aktaramazsa, **EGL dmabuf import** (`EGL_EXT_image_dma_buf_import_modifiers`) kullanılır. GL shader ile RGB→NV12 dönüşümü yapılır ve VA'nın içe aktarabildiği bir NV12 yüzeyine yazılır. Bu, gpu-screen-recorder'ın kullandığı yoldur ve yine kopyasızdır.

**Elenenler:**
- XShmGetImage / GStreamer `ximagesrc`: kare başına 21.7 MB, yani ≈1.3 GB/s CPU memcpy, üstüne CPU renk dönüşümü. 1–2 çekirdek tüketir. Sadece Faz 0 kıyas referansı olarak kullanılır.
- XComposite + EGL texture-from-pixmap: kopyasız ama X tarafında senkronizasyon karmaşık. KMS yolu varken gereksiz.
- PipeWire/portal: X11'de yok.
- evdi: K-01'de elendi.

---

### K-05 Kare zamanlaması (frame pacing) ve hasar odaklı kodlama

**Karar:** İki durumlu bir döngü:
- **Boşta durum:** Host, DP-N bölgesi için **XDamage** olayını bekler. vblank uyanışı yoktur, CPU tamamen uykudadır.
- **Aktif durum:** İlk hasar olayıyla geçilir.
  - **Saat:** DP-N CRTC'nin donanım vblank'i (`drmCrtcQueueSequence` veya `drmWaitVBlank`). Serbest çalışan bir zamanlayıcı **kullanılmaz**.
  - **Değişiklik tespiti:** Her vblank'te birincil plane'in `FB_ID`'si kontrol edilir. TearFree yalnızca hasar olduğunda flip ettiği için **FB_ID değiştiyse yeni kare var** demektir (G3: Mutter X11'de bu içerik değişimi anlamına gelmez, aynı kareler kodlanır, bkz. aşağıdaki kısıt). Değişmediyse hiçbir şey kodlanmaz.
  - ~150 ms boyunca yeni FB gelmezse tek bir **"iyileştirme karesi"** gönderilir (düşük QP P-kare, K-10) ve boşta duruma dönülür. İyileştirme karesi hareket sırasında oluşan sıkıştırma izlerini temizler ve metin en keskin haline gelir.
- XDamage dikdörtgenleri ayrıca ROI/QP ipucu ve telemetri için toplanır.

**Gerekçe:** Ekran 60 Hz'te değiştiğinde tam 60 fps elde edilir. Durağanken sıfır uyanış, sıfır iş ve sıfır video trafiği vardır. Bu, güç ve gecikme açısından optimaldir. vblank'e kilitli olmak, ekranla aynı ritmi ve en düşük faz gecikmesini sağlar. İlk hasar karesinde en fazla bir vblank beklenir (≤16.7 ms), bu da kaçınılmaz ekran fazıdır.

**Karışık yenileme hızı notu:** Mutter X11 tek bir saatle boyar. eDP 144 Hz'teyken 60 Hz'lik DP-N, 144 Hz'lik boyamalardan örnek alır ve harekette hafif düzensiz kadans (2-3-2) oluşur. Statik metin ve belge kullanımında bu görünmez. Kaydırma ve videoda hafif fark edilebilir. Politika K-23'te.

**Doğrulama [DOĞRULANDI, G3 — önemli kısıt]:**
- FB_ID flip başına değişiyor (2 buffer). Kaydırma ve videoda 60 FB/s, aralık p50 16.712 ms.
- **Ancak GNOME 46 Mutter X11, her karede tüm sahneyi yeniden çizip tam ekran hasar bildiriyor.** Yalnızca eDP'de hareket varken bile DP-5 60 Hz'te flip ediyor (598/599). Root XDamage de her seferinde 4864×1840 tam ekran dikdörtgen veriyor. Yani FB_ID ve XDamage, *DP-5 içeriği değişti mi* sorusuna bu masaüstünde cevap vermiyor.
- **Karar:** Tetikleyici "vblank + FB_ID değişimi" olarak kalır. Laptop ekranında hareket varken DP-5 için aynı içerikli kareler kodlanır ve gönderilir: **117 bayt/kare, 0.06 Mbps** (ölçüldü). Referans zinciri bozulmaz, gecikmeye etkisi yok. Maliyet, VCN'nin çalışmaya devam etmesi.
- "Boşta sıfır iş" hedefi, **tüm masaüstü durağanken** geçerli. Boşta durumda XDamage olayı da gelmez.
- **Opsiyonel optimizasyon (S13'te güç ölçümüne bağlı):** önceki kareyle GPU'da karo farkı (~0.5 ms compute) alıp değişmeyen karelerde kodlamayı atlamak.
- vblank beklemesi çıkış açıldıktan veya mod değiştikten sonra birkaç yüz ms `EBUSY` dönebilir. 50 ms aralıkla yeniden denenir (G3).

---

### K-06 Fare imleci

**Karar:** Donanım imleci ayrı bir cursor plane'de olduğu için birincil FB'de görünmez. İmleç:
- **Şekil:** `XFixesSelectCursorInput` + `XFixesGetCursorImage` ile alınır (ARGB, hotspot). Yalnızca değiştiğinde, `CURSOR_SHAPE` mesajı ile gönderilir. Tablette şekil kimliği ile önbelleklenir.
- **Konum:** XInput2 raw motion olaylarıyla alınır, 120 Hz'e kadar birleştirilir. Boşta durumda da yalnızca bu olaylar kullanılır, vblank uyanışı gerekmez. İmleç hareketi cursor plane'de olduğu için FB hasarı üretmez ve video kodlamayı tetiklemez. DP-N koordinat sistemine çevrilir ve `CURSOR_POS` ile gönderilir. İmleç başka bir monitördeyse `visible=0` gönderilir.
- Tablette GLES geçişinde sprite olarak çizilir (K-17).

**Gerekçe:** İmleç videodan **bağımsız ve daha düşük gecikmeyle** hareket eder, çünkü encode ve decode beklemez. İmleç hareketi için kare kodlamak gerekmez, bu da bant genişliği ve güç tasarrufu sağlar. Alternatif olan X'te yazılım imleci (`SWcursor`) laptop ekranını da etkiler ve her imleç hareketini tam bir kare kodlamaya çevirir, **elendi**.

---

### K-07 Renk dönüşümü ve renk uzayı

**Karar:**
- Dönüşüm: **VA-VPP** (radeonsi, GPU shader) ile XRGB8888/ARGB8888'den **NV12**'ye.
- Varsayılan renk [G8, S03]: **BT.709, full range**. Kodlayıcı VUI'sine (`colour_primaries/transfer/matrix = 1`, `video_full_range_flag = 1`) yazılır. VPP çıkışı `VA_SOURCE_RANGE_FULL`. Android çözücüye `KEY_COLOR_STANDARD = BT709` ve `KEY_COLOR_RANGE = FULL` verilir.
- Full range [DOĞRULANDI (SurfaceView yolu), G8]: MTK çözücü + HWC, bit akışındaki `video_full_range_flag`'i doğru işliyor. Full etiketli akışta 0/235/255 ayrı seviyelerde, limited akışta 16→0 ve 235→255. Bayrak, `MediaFormat` ipucundan önce geliyor.
- Full range [DOĞRULANDI, GLES yolu, S09]: AImageReader → EGLImage → OES yolunda da aynı sonuç. VUI bayrağı belirleyici, `KEY_COLOR_RANGE`/CONFIG ipucu etkisiz. Karar değişmedi (`docs/olcumler/G8-renk-araligi.md`, `S09-android-istemci.md`).
- Kroma 4:2:0. VCN4 4:4:4 kodlamaz. Renkli metin saçaklanması, yüksek bit hızı tavanı, idle iyileştirme karesi (K-05) ve 2× tamsayı ölçek ile en aza indirilir.

**Gerekçe:** Full range, G8'de SurfaceView yolunda, S09'da GLES yolunda doğrulandı. Limited yedek olarak kalır (tek bayrak).

---

### K-08 Encoder donanımı

**Karar:** **AMD VCN 4.0 (780M) üzerinden VA-API.** NVENC **kullanılmaz**.

**Gerekçe:**
- Scanout buffer AMD VRAM'de. VCN aynı GPU olduğu için **dmabuf ile sıfır kopya**.
- NVENC kullanmak için AMD VRAM'den sistem RAM'ine, oradan NVIDIA'ya kopya gerekir (native'de ≈1.3 GB/s PCIe trafiği, 1–2 kare ek gecikme). Ayrıca dGPU on-demand modundan uyanır ve sürekli watt harcar. Toplamda gecikme, güç ve karmaşıklık artar.
- VCN4 4K60 kodlamayı rahatça kaldırır. 2944×1840@60 (325 MP/s) bu sınırın altında, 1472×920 ise çok altında.

**Doğrulama [DOĞRULANDI, G5]:**
- Import + VPP + HEVC encode, native:
  - **varsayılan DPM'de p50 9.09 / p95 9.18 ms.** Ölçüm sırasında VCN ve GFX saati en düşük kademede (800 MHz) kalıyor, çünkü yük ≈%54.
  - **DPM high'da (vclk 2400 MHz) p50 3.81 / p95 4.12 ms.**
- 1472×920: 2.76 / 1.32 ms (varsayılan / high).
- Süre piksel sayısıyla doğrusal. Kalite kademesi (32 kademe) süreyi değiştirmiyor.
- VCN intra-refresh (rolling row/column) ve MaxFrameSize mevcut (yetenek dökümü).
- **Ek karar [DOĞRULANDI, S07, 2026-12-03]:** Akış aktifken VCN saati **libdrm_amdgpu stable pstate `MIN_SCLK`** ile yükseltilir (`AMDGPU_CTX_OP_SET_STABLE_PSTATE`). `MIN_SCLK` ioctl'ü reddedilirse `STANDARD` denenir. **`PEAK` kullanılmaz.** Ölçüm ([belge](docs/olcumler/S07-pstate-olcum.md)):
  - `MIN_SCLK`, `STANDARD` ve `MIN_MCLK`, `PEAK` ile aynı VCN hızını verir (vclk 2400 MHz). Native paced p95 ≈ 6.2 ms (sentetik), seviye yokken (NONE) 11.4–13.8 ms. CPU cezası yok, güç ≈ 19–21 W.
  - `PEAK` 35–40 W çeker ve APU'nun ortak güç bütçesi yüzünden CPU'yu aralıklı olarak ≈8× yavaşlatır.
  - Gerçek ekran koşusu (`docs/olcumler/ekler/s07/boost.log`, `noboost.log`): PEAK ile native p95 4.37 ms, boost yokken 8.97 ms. CPU %6.27 (PEAK) / %1.10 (boost yok). PEAK'in CPU ve güç maliyeti kazancı haklı çıkarmıyor.
  - İoctl, render node üzerinde ayrıcalıksız çalışır (root, udev veya setcap gerekmez).
  - Seviye değişince ioctl 11–16 ms sürer. Bu yüzden geçiş **yakalama iş parçacığında yapılmaz**: Governor'ın kendi düşük öncelikli (nice +5, SCHED_FIFO asla) yardımcı iş parçacığı "son istenen durumu" uygular (latest-wins). Yakalama iş parçacığı yalnızca istek bırakır.
  - Bırakma histerezisi: Idle'a düşünce 2 s kesintisiz Idle geçmeden boost kapatılmaz (Active dönerse iptal). Active'de boost hemen açılır. Yıkımda bağlam kapanır, kernel pstate'i geri yükler (çökme/SIGKILL güvenli).
  - Yedek (opsiyonel, kurulmaz): udev ile yetkilendirilmiş sysfs `manual` + yalnızca `pp_dpm_vclk` yüksek kademe. Yalnızca stable pstate yolu çalışmazsa denenir.
  - İkisi de olmazsa varsayılan saatte ≈9.2 ms kabul edilir (KPI bütçesi tutuyor).
- Akış boşa düşünce saat bırakılır (güç), 2 s histerezisle.

---

### K-09 Codec

**Karar [DOĞRULANDI, G5 + G6, S03]:** **HEVC Main (8-bit, 4:2:0).** S03 ölçümleri:
- AV1, HEVC'ye göre çözmede ≈0 ms, kodlamada ≈0.6 ms iyi. ≥ 2 ms kuralını karşılamıyor.
- H.264 çözmede ≈1.5–2 ms hızlı, ama aynı SSIM için ≈2–2.3 kat bit gerektiriyor (G6 kalite tablosu). Hareketli içerikte aktarım ve P-kare tavanı kaybı kazancı yiyor.

Yedekler:
- **AV1:** Faz 0'da A/B ölçüldü (G5/G6): kazanç yok, elendi.
- **H.264 High @ Level 5.2:** Son çare uyumluluk yedeği.

**Gerekçe (encoder, decoder ve taşıma birlikte değerlendirildi):**
- Bant genişliği darboğaz değil: referans bağlantı USB 2.0 + adb bile 24.7 MB/s sağlar (G7). Ama büyük kare boyutu doğrudan aktarım gecikmesi demek. HEVC, H.264'e göre aynı kalitede ~%30–40 daha küçük kare üretir ve bu kare başı transfer süresini kısaltır.
- H.264, 2944×1840@60'ta **Level 5.2** gerektirir (21 160 MB × 60 = 1.27 M MB/s > 5.1 sınırı 983 040). Mobil çözücülerde 5.2 desteği belirsizdir. HEVC bu çözünürlükte standart 4K60 profili içinde kalır.
- AV1, Mesa'nın VCN encode yolunda ve MediaTek çözücü düşük gecikme davranışında HEVC'den daha az olgun. Kazancı sıkıştırma oranında, bu projede ise darboğaz sıkıştırma değil. Bu yüzden ölçüm sonucuna bırakıldı.
- HEVC boyut hizalaması [G11, S02]: VCN4 kodlanan boyutu **genişlikte 64'e, yükseklikte 16'ya** hizalar (FFmpeg 2208×1380 → 2240×1392).
  - Ürün kuralı: `coded = align(w,64) × align(h,16)`. Görünür boyut, host'un packed SPS'indeki conformance window ile kırpılır. Mesa bu alanları ayrıştırıp kullanıyor.
  - Modlar:

    | Mod | coded | Kırpma |
    |---|---|---|
    | 2944×1840 | 2944×1840 | yok |
    | 2208×1380 | 2240×1392 | var |
    | 1960×1224 | 1984×1232 | var |
    | 1472×920 | 1472×928 | var |

  - FFmpeg 6.1 `hevc_vaapi` bu kırpmayı yanlış yazıyor (2240×1388). Bu yüzden S03 test akışlarının ölçekli modları yazılımla üretildi.
  - S07'de kendi header yazıcımızla 4 modda `ffprobe` doğrulaması yapılır. G10'da tablet çözücüsünde doğrulanır.
- AV1 notu [G5]: VCN4'te AV1 kodlaması HEVC'den ≈%10 hızlı (5.3 ve 5.9 ms/kare, çözme dahil kaba ölçüm). Nihai karar G6 (S03) ile verildi: HEVC.

---

### K-10 Encoder parametreleri (Faz 0 sonrası değerler, S13'te ince ayar)

| Parametre | Değer | Gerekçe |
|---|---|---|
| GOP | **Sonsuz.** IDR yalnızca oturum başında, mod değişiminde veya istemci isteğinde (`REQUEST_IDR`) | Kablo kayıpsız (TCP). Periyodik IDR yalnızca boyut patlaması yaratır |
| Kare tipi | Low-delay **P**, B-frame = 0, 1 referans | Çözücü yeniden sıralama tamponunu sıfırlar |
| SPS DPB alanları (HEVC) | `sps_max_num_reorder_pics[0]=0`, `sps_max_dec_pic_buffering_minus1[0]=1` (1 referans + mevcut resim), `sps_max_latency_increase_plus1[0]=0` | Çözücünün kare tutmasını engelleyen en önemli genel ayar. HEVC'de bu alanlar VUI'de değil SPS gövdesindedir |
| SPS/PPS/VPS + slice header | **[DOĞRULANDI, G11]** Host; VPS, SPS, PPS'i (IDR'de) **ve her karenin slice header'ını** kendi bitwriter'ıyla üretip packed header olarak gönderir (VA_ENC_PACKED_HEADER_SEQUENCE + SLICE, FFmpeg modeli). Mesa VCN parametre setlerini kendisi üretmez. Packed slice header yoksa hiçbir header yazmaz (`radeon_vcn_enc.c`). Gönderilen SPS'i ayrıştırıp DPB, VUI ve kırpma alanlarını aynen yeniden yazar. Çıktı SPS'ini değiştirmeye (rewrite) **gerek yok** | VUI ve DPB üzerinde tam kontrol |
| Hız kontrolü | **Host tarafı hız kontrolü:** VA **CQP** modunda kare başı QP host tarafından seçilir. Son kare boyutlarına göre hedef bit bütçesi izlenir. Native: hedef ortalama 40 Mbps. 2× mod: 20 Mbps | Normal kareler, IDR ve iyileştirme karesi tek mekanizmayla, birbiriyle çelişmeden yönetilir. G12 ile doğrulanır |
| Kare boyutu tavanı | **Normal P-kareler:** ≈250 KB (native) / ≈125 KB (2×). CQP modunda tavan **yalnızca host QP seçimiyle** uygulanır: önceki kare boyutları ve hasar alanından tahmin yapılır, kare tavanı aşarsa sonraki karelerin QP'si yükseltilir. `VAEncMiscParameterBufferMaxFrameSize` yalnızca VBR yedeğinde kullanılır, CQP'de etkisizdir. **Muaf:** IDR (oturum başı, tek sefer, ≤2 MB) ve iyileştirme karesi (≤1 MB, ekran durağanken gönderildiği için gecikmeyi etkilemez) | Etkileşim sırasında aktarım gecikmesi sınırlı kalır. `KEY_MAX_INPUT_SIZE` = 2 MB muaf kareleri karşılar (K-16) |
| Yedek hız kontrolü | Kare başı CQP desteklenmezse: VBR (hedef 40 / tepe 120 Mbps native), VBV ≈1 kare. İyileştirme karesi, kısa süreli RC parametre değişikliğiyle gönderilir; bu da olmazsa iyileştirme karesinden vazgeçilir | |
| **Bağlantı profili [G7; USB 2.0 = REFERANS, 2026-11-20]** | Host, tabletin USB `speed` değerini sysfs'ten okur. **USB 2 (480) — referans ve varsayılan profil:** P-kare tavanı `max(48 KB, 96 KB × r)`, IDR ≤ 384 KB, iyileştirme ≤ 192 KB, ortalama hedef `max(10, 20 × r)` Mbps. **USB 3 (≥5000) — otomatik bonus profil, doğrulanmamış:** yukarıdaki büyük değerler. USB 3 kablosu olan bir katkıcı ölçerse doğrulanır. Hız okunamazsa USB 2 profili kullanılır. USB 2'de kullanıcıya yalnızca bilgi notu gösterilir (uyarı değil) | Ürün herhangi bir USB kabloyla çalışmalı (kullanıcı kararı: USB 3 kablo yok, topluluğun çoğunda da yok). adb'de imleç video baytlarıyla aynı FIFO'da bekliyor; USB 2 tavanları aktarımı ≤ 4 ms'de tutar (G7) |
| Asenkron derinlik | 1 (kuyruk yok) | Tek giriş, tek çıkış |
| Slice | 1 | MediaCodec kısmi AU kabul etmez. Çoklu slice'ın kazancı yok |
| Kalite ön ayarı | Belirtilmez (0). G5'te 32 kademenin hiçbiri süreyi kısaltmadı; süreyi belirleyen VCN saati (K-08) | |
| İyileştirme karesi | ~150 ms durağanlık sonrası QP ≈ 18–20 tek P-kare | K-05 |
| Intra-refresh | Varsayılan kapalı. IDR boyut patlaması ölçülürse açılır | Kayıpsız bağlantıda gerekmez |

---

### K-11 Host yazılım stack'i

**Karar:**
- **Dil:** C++20. **Build:** CMake + Ninja.
- **Kütüphaneler:**
  - `libdrm` (KMS, PRIME, vblank)
  - `libva` + `libva-drm` (import, VPP, encode, **doğrudan API**)
  - `xcb` + `xcb-randr`, `xcb-xfixes`, `xcb-damage`, `xcb-xinput` (Xlib değil, asenkron ve düşük ek yük)
  - `libudev` (USB tak/çıkar)
  - `gio-2.0` GDBus (yalnızca Mutter `DisplayConfig` çağrıları, eşzamanlı, ana döngü yok) [2026-12-13, S08]
- **Süreç:** Tek daemon `maya-hostd`, systemd **user** servisi. İş parçacıkları:
  - X olay iş parçacığı: RandR, XFixes, Damage, XI2
  - Yakala+kodla iş parçacığı: vblank sürümlü, `SCHED_FIFO` veya yüksek nice
  - Gönderici
  - Kontrol iş parçacığı
- **adb entegrasyonu:** `adb` CLI süreci başlatmak yerine adb server protokolü (`localhost:5037`, `host:transport:<serial>`, `reverse:forward:…`) doğrudan konuşulur. adb server yoksa `adb start-server` bir kez çalıştırılır.
- **FFmpeg/GStreamer:** Ürün kodunda **yok**. Sadece Faz 0 hızlı deneylerinde CLI olarak kullanılır (`ffmpeg -f kmsgrab … hevc_vaapi`).

**Gerekçe:**
- Doğrudan libva; packed header (VUI kontrolü), maks. kare boyutu, kare başı QP, intra-refresh, IDR zorlama ve yüzey yeniden kullanımında tam kontrol sağlar. FFmpeg'in `_vaapi` sarmalayıcısı bunların bir kısmını açmıyor (intra-refresh gibi).
- GStreamer kuyrukları gecikme ekler ve bir KMS kaynağı yok.
- C++, tüm C API'lerine (libdrm, libva, xcb) sürtünmesiz erişim verir. Ayrıca referans projeler (Sunshine, gpu-screen-recorder) C/C++. Rust'un bu alandaki bağlayıcıları (cros-libva, drm-rs) olgun ama ek katman ve risk getirir.

---

### K-12 Taşıma katmanı (USB transport)

**Karar [DOĞRULANDI, G7 — USB 2.0 referans bağlantıda; USB 3 opsiyonel/doğrulanmamış]:** **`adb reverse` TCP tüneli** üzerinden iki ham TCP soketi.

**G7 ölçümleri (USB 2.0, 480 Mbps):**
- adb: 24.7 MB/s, 256 KB p50/p99 11.6/18.7 ms, 2 MB 94/105 ms.
- AOA: 9.6 MB/s, 256 KB 19.3/98.2 ms, 2 MB 207/492 ms.
- Tek seçim ölçütüne göre adb birincil. AOA hiçbir ölçütü karşılamıyor, adb'den kötü.
- AOA (`f_accessory`) bulguları G7 belgesinde: mesaj semantiği, 16 KiB okuma, `available()` EINVAL, reset gereksinimi. AOA M6/S15'ten çıkarıldı.
- adb, iki soketi tek USB borusunda FIFO çokluyor. Büyük video kareleri imleç mesajını bekletiyor (2 MB IDR sırasında imleç p50 41 ms). Uygulama tarafında parça boyutu etkisiz (32/64/128 KB aynı). Çare kareleri küçük tutmak: **bağlantı hızına duyarlı RC profili** (K-10).

Soketler:
- `video`: host dinler `tcp:27183`, tablet `localhost:27183`'e bağlanır.
- `control`: `tcp:27184`.
- Her iki uçta `TCP_NODELAY`. Gönderici soket buffer'ı küçük tutulur (≈2 tepe kare), çünkü kuyruk birikmesi yerine uygulama seviyesinde geri basınç kullanılır (K-14).
- **Kablo [2026-11-20, kullanıcı kararı]:** **herhangi bir veri kablosu** (USB 2.0 yeterli; referans ölçümler A-C USB 2.0 kabloyla). USB 3.x kablo varsa host bunu algılar ve daha yüksek bit hızı tavanlı USB 3 profilini otomatik kullanır (daha keskin görüntü, özellikle hareketli içerikte). Kurulum belgesi bunu "opsiyonel iyileştirme" olarak anlatır.
- **USB 3 kablo [2026-12-13, kullanıcı]:** Kullanıcı bir USB-C↔USB-C USB 3 (≥5 Gbps veri) kablo alıyor. **Geliştirme ve tüm KPI'lar USB 2.0 ile devam eder; referans değişmez.** Kablo geldiğinde S13 [6b] USB 3 tekrarı yapılır. Ölçümle USB 3 profili doğrulanır/ayarlanır ve "doğrulanmamış bonus" etiketi kalkar. Hedef: final üründe iki profil de ölçülmüş olsun, kabloya göre otomatik seçim (K-10). Kablo gelmezse eski kural geçerlidir (⏭, v1.0 etkilenmez).

**Gerekçe:**
- Kullanıcının istediği "USB üzerinden ham soket" semantiğini birebir sağlar.
- scrcpy ile kanıtlanmış bir yoldur [DOĞRULANDI, scrcpy `develop.md`].
- adbd, FunctionFS (AIO) ile USB 2.0'da 24.7 MB/s verim sağlıyor (G7). Küçük mesaj RTT p50 1.4–1.7 ms, p99 6.7–8.2 ms.
- Kablo kayıpsız olduğu için TCP'nin kayıp kaynaklı head-of-line bloklaması pratikte oluşmaz.
- Video ve kontrol ayrı soketlerdedir. Ancak adb iki akışı tek USB bulk borusunda, adb paketi düzeyinde çoklar. Bu yüzden büyük bir kare imleç mesajını kısa süre geciktirebilir. Video soketine ≤64 KB'lık parçalarla yazılır (G7: adb'de etkisiz ama zararsız). Asıl çare kare boyutunu bağlantı hızına duyarlı RC profiliyle sınırlamaktır (K-10). Büyük kareler zaten IDR veya iyileştirme karesi gibi seyrek durumlardır.
- UDP yalnızca USB tethering ile mümkün, adb UDP tünellemez. Kayıpsız kabloda UDP'nin TCP'ye üstünlüğü yok.

**Değerlendirilen alternatifler:**

| Alternatif | Durum |
|---|---|
| **AOA 2.0** (libusb + UsbAccessory, ham bulk) | **Elendi (G7, USB 2.0): adb birincil.** Faz 0'da kıyaslanan ikincil arka uçtu. Artıları: geliştirici modu gerekmez, ek atlama yok, kablo takılınca uygulama otomatik açılır. Riskleri: Android 14–16'da destek durumu kesin değil (accessory modu belgelerde duruyor, AOA2 ses kısmı 8.0'da kaldırıldı); `f_accessory` 16 KB istek tamponu ile verim belirsiz; her takışta yeniden numaralandırma. **Tek seçim ölçütü (G7):** adb, G7 başarı ölçütlerinden herhangi birini karşılamazsa **ve** AOA hem karşılar hem de 250 KB P-kare p99'unda adb'den ≥2 ms daha iyiyse, AOA birincil olur. Bu durumda S05–S08'deki taşıma görevleri AOA'ya göre yapılır (M1 değişir) ve M6'dan çıkar. Aksi halde adb birincil kalır ve AOA M6'da opsiyoneldir. Protokol katmanı taşıma bağımsız tasarlandığı için değişim maliyeti düşük. |
| USB tethering (NCM) + UDP/TCP | Elendi. Her bağlantıda kullanıcı tethering'i elle açmalı ve laptopun varsayılan rotası ele geçirilebilir. Performans avantajı kayıpsız kabloda yok denecek kadar az. |
| Tablet USB host / FunctionFS gadget | Root veya özel kernel gerektirir, elendi. |

---

### K-13 Uygulama protokolü (maya-proto v1)

**Karar:** İki uç da C++ olduğu için tek bir paylaşılan C başlık dosyası (`protocol/maya_proto.h`) kullanılır. Little-endian, sabit 24 baytlık başlık:

```
struct MsgHeader {          // 24 bayt
  uint32 type_len;          // üst 8 bit: mesaj tipi, alt 24 bit: payload uzunluğu (≤16 MB)
  uint32 seq;               // kanal başına artan sıra
  uint64 t_capture_us;      // host monotonic saatte yakalama zamanı (vblank zamanı)
  uint32 flags;             // KEYFRAME, CONFIG, REFINEMENT, …
  uint32 reserved;
};
```

| Kanal | Yön | Mesaj | İçerik |
|---|---|---|---|
| control | T→H | `HELLO` | proto sürümü, panel w/h/PPI, desteklenen codec'ler + `areSizeAndRateSupported` sonuçları, panel yenileme hızları, Android sürümü. (USB bağlantı hızı tablette okunamaz; host bunu sysfs `/sys/bus/usb/devices/*/speed` üzerinden kendisi okur) |
| control | H→T | `CONFIG` | codec, kodlanan w/h, mantıksal mod, ölçek filtresi ipucu, renk (709/full), oturum kimliği |
| video | H→T | `VIDEO_AU` | Annex-B erişim birimi (IDR'de VPS/SPS/PPS in-band) |
| control | H→T | `CURSOR_SHAPE` | şekil kimliği, w/h, hotspot, ARGB8888 |
| control | H→T | `CURSOR_POS` | x, y (kodlanan çözünürlükte), şekil kimliği, görünür |
| control | iki yön | `PING/PONG` | saat ofseti tahmini (NTP tarzı 4 zaman damgası) |
| control | T→H | `REQUEST_IDR` | çözücü hatası veya yeniden başlatma |
| control | T→H | `STATS` | saniyede bir: alınan/çözülen/çizilen kare, decode ve render süreleri, uçtan uca gecikme dağılımı |
| control | iki yön | `BYE` | düzgün kapanış |

**Gerekçe:**
- Sabit başlık, sıfır ayrıştırma maliyeti sağlar.
- Yakalama zaman damgası ve saat senkronu sayesinde uçtan uca gecikme her kare için ölçülebilir (K-22).
- `HELLO`'daki yetenek bilgisiyle host, codec ve çözünürlüğü tabletin gerçek kapasitesine göre otomatik seçer.

---

### K-14 Akış kontrolü ve geri basınç

**Karar:**
- Host'ta **en fazla 1 kare "uçuşta"** tutulur, yani sokete yazılmış ama henüz gönderilmemiş durumda. Gönderici meşgulse yeni FB_ID değişikliği **kodlanmaz**, sadece "kirli" işaretlenir. Gönderici boşalınca en güncel FB kodlanır.
- P-kareler **asla kodlandıktan sonra atılmaz**, çünkü referans zinciri kırılır. Atlama kodlamadan önce yapılır.
- Tablette:
  - Ağ iş parçacığı AU'ları sırayla çözücüye verir.
  - Çözücü çıktısında yalnızca **en son kare** render edilir (`acquireLatestImage`), birikmiş eski kareler bırakılır.
  - Çözücü hatasında `flush` + `REQUEST_IDR` gönderilir.

**Gerekçe:** Herhangi bir aşama yavaşlarsa kuyruk büyümez ve gecikme sabit kalır. Sistem yavaşlarsa kare hızı düşer ama gecikme artmaz. Bu, etkileşimli bir monitör için doğru önceliktir.

---

### K-15 Android istemci stack'i

**Karar:**
- **Kotlin kabuk:**
  - Activity ve yaşam döngüsü
  - İzinler, tam ekran ve immersive mod (`WindowInsetsController`, `FLAG_KEEP_SCREEN_ON`, yatay kilit, `layoutInDisplayCutoutMode=SHORT_EDGES`)
  - Ayarlar ekranı
  - Teşhis ekranı (`MediaCodecList` yetenekleri, `getSupportedVendorParameters()`)
  - Dokunma hareketleri (zoom/pan)
- **C++ (NDK) çekirdek, sıcak yol:**
  - POSIX soket okuma
  - `AMediaCodec` (async callback)
  - `AImageReader` (`AIMAGE_FORMAT_PRIVATE`, `AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE`)
  - `AHardwareBuffer` → `EGLImageKHR` → `GL_TEXTURE_EXTERNAL_OES`
  - EGL/GLES 3 render
  - `APerformanceHint` (ADPF) ile decode/render iş parçacıkları için performans ipucu
- **Hedefler:** `minSdk 34` (Idea Tab Pro Android 14 ile çıktı), `targetSdk` en güncel kararlı sürüm. Build: Gradle + CMake (NDK).
- Sıcak yolda kare başı tahsis yok, havuzlanmış buffer'lar kullanılır.

**Gerekçe:**
- MediaCodec gecikmesi HAL'da belirlenir, dil fark yaratmaz. Ancak **AImageReader + AHardwareBuffer + EGLImage** zinciri yalnızca NDK'dan tam erişilebilir. Bu zincir, SurfaceTexture'ın `updateTexImage` kilitlenmesi ve gizli tamponlaması olmadan "en son kareyi al" denetimi verir.
- NDK, GC duraklamalarını sıcak yoldan tamamen çıkarır.
- Kotlin, Android API'lerinde (izin, UI, hareket) en verimli seçenektir.
- **Elenen:** Saf Kotlin + SurfaceTexture: daha basit ama tampon ve gecikme denetimi zayıf. TextureView: ekstra GPU kopyası ve +1 kare gecikme.

---

### K-16 Çözücü yapılandırması (MediaCodec)

**Karar [DOĞRULANDI, G6]:** **`c2.mtk.hevc.decoder.lowlatency`** açıkça seçilir. Yalnız bu bileşen `FEATURE_LowLatency` bildiriyor; gecikmesi normal bileşenle eşit. Yedek: `c2.mtk.hevc.decoder`. `isHardwareAccelerated` ve `areSizeAndRateSupported(w, h, 60)` kontrol edilir.
- Ölçüm (native, cfg2): p50 ≈10, p95 ≈13 ms; 1472×920: ≈7 / 10 ms. Tutulan kare 1–2.
- Gecikmeyi asıl düşüren **operating-rate** (yokken ≈16–19 ms). `low-latency` anahtarı tek başına etkisiz.
- 87 koşuda bir kez `CodecException 0x80000000` (çözücü Released) görüldü. CodecException'da codec yeniden oluşturulur ve `REQUEST_IDR` gönderilir (K-14), **zorunlu**.

MediaFormat:

| Anahtar | Değer | Kaynak |
|---|---|---|
| `low-latency` (`KEY_LOW_LATENCY`) | 1, `FEATURE_LowLatency` destekleniyorsa | Android API 30+ |
| `vdec-lowlatency` | 1, **MediaTek düşük gecikme anahtarı** | Moonlight `MediaCodecHelper.java` [DOĞRULANDI] |
| `KEY_OPERATING_RATE` | `Short.MAX_VALUE` (destekliyorsa), yoksa `KEY_PRIORITY = 0` | Moonlight [DOĞRULANDI] |
| `KEY_MAX_INPUT_SIZE` | ≥ tepe IDR boyutu (≈2 MB) | |
| `KEY_COLOR_STANDARD/RANGE/TRANSFER` | BT709 / FULL / SDR | K-07 (G8). Bit akışı VUI'si zaten belirleyici |
| Codec config | IDR önünde in-band VPS/SPS/PPS + ilk açılışta `csd-0` | |

Vendor parametreleri [DOĞRULANDI, G6]: 37 adet `vendor.mtk.vdec.*` / `vendor.mtk.ext.vdec.*` var, doğrudan bir low-latency anahtarı yok. `vendor.mtk.vdec.cpu.boost.mode.value=1` ≈0.5 ms kazandırıyor (gürültü sınırında). Güç etkisiyle birlikte S13'te değerlendirilir. `vendor.mtk.ext.vdec.vpp.*` (kare enterpolasyonu/ölçekleyici) **kapalı kalmalı** (varsayılan).

---

### K-17 Render (çizim)

**Karar:**
- Çözücü çıktısı `AImageReader`'a gider. Render iş parçacığı `onImageAvailable` geldiğinde **hemen** `acquireLatestImage` çağırır ve EGLImage dokusunu örnekler.
- Tek GLES 3 geçişinde şunlar yapılır:
  1. **Ölçek filtresi:** 2× modda tamsayı nearest, kesirli modlarda Catmull-Rom + hafif keskinleştirme, native'de 1:1
  2. **Zoom/pan dönüşümü** (K-19)
  3. **İmleç sprite'ı** (alfa karışımlı)
  4. İsteğe bağlı teşhis overlay'i (fps, gecikme)
- Çizim, `SurfaceView` yüzeyine bağlı EGL penceresine yapılır. Kare gelir gelmez `eglSwapBuffers` çağrılır. Choreographer'a göre bekletme yapılmaz.
- Yüzeye `setFrameRate(...)` uygulanır (K-18).
- İmleç yalnızca hareket ettiyse, son video dokusu yeniden kullanılarak sadece imleç güncellenir. Yeni bir decode beklenmez.

**Gerekçe:** Büyütme, imleç ve zoom zaten bir GPU geçişi gerektiriyor ve tek geçişte birleştirmek en ucuz yol. Dimensity 8300'ün Mali-G615 **MC5** GPU'su (cihazın `GL_RENDERER` değeri, S09) için 2944×1840 tam ekran tek geçiş + swap: p50 1.2–3.5 ms, p95 2.4–6.3 ms [DOĞRULANDI: S09, `render_us`; iş parçacığı geçişi dahil, uzun koşuda DVFS/ısı etkisi S13'te incelenecek]. "Hemen çiz" yaklaşımı en düşük gecikme modudur (Moonlight'ın varsayılanı).

**İsteğe bağlı optimizasyon (Faz 0 ölçümüne bağlı):** Native mod + zoom kapalı + imleç ayrı overlay katmanı durumunda, çözücü doğrudan SurfaceView'a çıktı verebilir (HWC overlay, GPU geçişi yok). GLES yolu ölçümde ≥1 kare ek gecikme gösterirse bu "geçiş modu" eklenir.

---

### K-18 Tablet panel yenileme hızı

**Karar [KARARIM]:** Panel destekliyorsa **120 Hz**, desteklemiyorsa 60 Hz kullanılır.
- **Birincil mekanizma:** `WindowManager.LayoutParams.preferredDisplayModeId`. `Display.getSupportedModes()` içinden panel çözünürlüğünde 120 Hz mod seçilir.
- **İpucu:** `Surface.setFrameRate(60, FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)`. Bu yalnızca içerik hızını bildirir, 120 Hz'i tek başına seçtirmez.
- G9, gerçekte seçilen modu `Display.getMode()` ile doğrular.
- 144 Hz **kullanılmaz**.

**Gerekçe:**
- Akış 60 fps. 120 Hz panel 60'ın tam 2 katı olduğu için titreşim (judder) yok. Ayrıca yeni kare en fazla 8.3 ms içinde taranır, 60 Hz'te bu süre 16.7 ms. Bu, ortalama ~4 ms gecikme kazancıdır.
- 144 Hz, 60'ın tamsayı katı değil (2.4×) ve düzensiz kare süreleri yaratır.
- Güç maliyeti küçük ve takılı kabloyla şarj ediliyor. Ayarlardan 60 Hz'e alınabilir.

---

### K-19 Tablet tarafı büyüteç (anlık zoom)

**Karar [KARARIM]:**
- **Pinch** ile 1×–6× arası zoom, **iki parmakla pan**, **çift dokunuş** ile sıfırlama.
- **"İmleci takip et"** anahtarı: zoom > 1 iken görünüm, PC imleci kenar bölgesine yaklaştıkça yumuşakça kayar. İmleç konumu zaten geliyor (K-06).
- Tüm hareketler **yalnızca tablette** işlenir, PC'ye girdi gönderilmez. Bu, kullanıcının "dokunmatik geri bildirim yok" kuralıyla uyumlu.
- Uygulama: K-17 geçişindeki dönüşüm matrisi. Zoom'da kesirli filtre (Catmull-Rom) devreye girer.

**Gerekçe:** Sistem ölçeği (K-03) kalıcı okunabilirliği çözer. Anlık büyüteç ise küçük bir ayrıntıya bakmak gibi geçici ihtiyaçları karşılar. Maliyeti sıfıra yakın, çünkü aynı shader geçişi kullanılıyor.

---

### K-20 Bağlantı yaşam döngüsü ve otomasyon

**Karar:**
1. **Bağlanınca:** `udev` kuralı Lenovo USB VID'ini (`17ef`) eşler ve `maya-hostd`'ye libudev üzerinden bildirir. Daemon:
   1. adb ile cihazın yetkili olduğunu doğrular.
   2. `adb reverse tcp:27183 tcp:27183` ve `tcp:27184` tünellerini kurar.
   3. Gerekirse uygulamayı `am start` ile başlatır.
   4. `HELLO` alınır.
   5. Sanal çıkışı **açar** (K-01: sysfs `status=on` veya RandR `--auto`). GNOME, `monitors.xml`'deki son konumu ve çözünürlüğü uygular. İlk kez bağlanıyorsa çıkış laptopun sağına yerleştirilir.
   6. TearFree on yapılır.
   7. `CONFIG` + IDR ile akış başlar.
2. **Mod değişince** (kullanıcı GNOME'dan çözünürlük değiştirdiğinde): RandR olayı gelir. Encoder yeniden yapılandırılır, `CONFIG` + IDR gönderilir. Tablet çözücüyü yeniden yapılandırır.
3. **Ayrılınca** (kablo çekildi veya uygulama kapandı): Soket kapanır. Daemon sanal çıkışı **kapatır** (RandR `--off` + `status=off`; `detect` kullanılmaz, bkz. K-01). Mutter pencereleri laptop ekranına geri taşır.
4. Daemon bir **systemd user** servisi (`maya-hostd.service`), oturumla başlar.

**Gerekçe:** "Kabloyu tak, monitör gelsin; çek, monitör gitsin." Pencereler görünmez bir ekranda kalmaz (anti-hedef).

---

### K-21 Yetkiler, güvenlik, Secure Boot

**Karar:**
- `maya-hostd` ikili dosyasına `setcap cap_sys_admin,cap_sys_nice+ep` uygulanır. Bu, KMS FB handle'ları ve gerçek zamanlı zamanlama için gerekli (Sunshine'ın kullandığı yöntem).
- Sanal çıkış açma/kapama için sysfs `status` dosyası root yetkisi ister. Bunun için küçük bir **polkit kuralı** veya bir **udev kuralı** (`cardX-DP-N/status` dosyasını `video` grubuna yazılabilir yapan) kullanılır. Hangisinin daha sade olduğu S11'de kesinleşir.
- Kernel parametresi gerekmez (S01 Yol A); EDID parametresi açılışta `maya-edid.service` ile yazılır (S11/S14). Secure Boot altında imzasız modül gerekmez. EDID firmware dosyası lockdown'dan etkilenmez [DOĞRULANDI].
- adb anahtarı standart (`~/.android/adbkey`). Tablette USB hata ayıklama tek seferlik onay ister.

**Gerekçe:** Secure Boot ve lockdown kapatılmadan çalışmak. DKMS veya imzalama gerektiren hiçbir bileşen yok.

---

### K-23 Karışık yenileme hızı politikası (eDP 144 Hz ↔ tablet 60 Hz)

**Karar [KARARIM → DOĞRULANDI, G13]:** Varsayılan olarak laptop eDP **144 Hz'te kalır**. Ayarlara **"Tablet bağlıyken laptop ekranını 60 Hz'e kilitle"** seçeneği eklenir, varsayılan olarak kapalıdır. Açıkken `maya-hostd` tablet bağlanınca eDP'yi RandR ile 60 Hz'e alır, ayrılınca 144 Hz'e geri döndürür.

**Gerekçe:** Kullanıcı laptopta 144 Hz kullanıyor. Masaüstü ve metin kullanımında karışık kadans görünmez. Kaydırma veya video ağırlıklı kullanımda 60 Hz kilidi, tablette mükemmel ve düzenli 60 fps kadansı sağlar. Etki G13'te ölçülür. Ölçümde fark belirginse varsayılan yeniden değerlendirilir.

---

### K-22 Telemetri ve ölçüm (performans felsefesinin doğrulanması)

**Karar:** Her karede şu zaman damgaları tutulur: `t_vblank`, `t_encode_start/end`, `t_send_end` (host) ve `t_recv`, `t_decode_out`, `t_render_swap` (tablet). Saat ofseti PING/PONG ile tahmin edilir. `STATS` mesajları host'ta loglanır, tablette isteğe bağlı overlay olarak gösterilir.

**Gerekçe:** "En performanslı yol" iddiası her değişiklikte sayılarla doğrulanmalı. KPI'lar (Bölüm 5) bu verilerle izlenir.

---

## 5. Performans Hedefleri (KPI)

| Metrik | Hedef (native 2944×1840) | Hedef (2× 1472×920) |
|---|---|---|
| Kare hızı (ekran sürekli değişirken) | 60 fps sabit, kare atlama < %0.5 | 60 fps sabit |
| Uçtan uca gecikme (DP-N vblank → tablet `eglSwapBuffers` dönüşü), p50 | < 30 ms | < 20 ms |
| Uçtan uca gecikme, p99 | < 45 ms | < 30 ms |
| Host CPU (`maya-hostd`, tüm iş parçacıkları, aktif akışta) | < %5 tek çekirdek | < %3 |
| Host uyanışları (durağan ekran, imleç hareketsiz) | ~0 vblank uyanışı (yalnızca XDamage bekleniyor) | aynı |
| dGPU durumu | **uykuda** (D3cold) | uykuda |
| Durağan ekranda USB trafiği | Video 0. Kontrol < 1 KB/s (2 s'de bir PING, 1 Hz STATS). İmleç yalnızca hareket ettiğinde | aynı |
| Ortalama bit hızı (masaüstü kullanımı) | 10–40 Mbps | 5–20 Mbps |

**Kabul ölçütü:** Bu tablo, §0 ve §3.2 için tek bağlayıcı hedeftir. **Tüm KPI'lar referans bağlantı USB 2.0 (480 Mbps, adb) üzerinde, USB 2 RC profiliyle ölçülür ve karşılanmalıdır** (2026-11-20). USB 3 sonuçları varsa ek bilgi olarak raporlanır. Ölçüm DP-N vblank'inden başlar. Mutter ve DDX'in kareyi üretme süresi (uygulama → compositor → flip), her fiziksel monitörde de var olan sistem gecikmesidir ve bu ölçüme dahil değildir. Ayrıca K-22 ile ayrı raporlanır.

---

## 6. Faz 0: Fizibilite Kapıları (kodlamadan önce ölçülecek)

Her test atılacak kısa bir deney (spike) olarak yapılır. Sonuçlar `docs/olcumler/` altına yazılır. **Bir kapı geçilmeden ilgili modül kodlanmaz.**

| # | Test | Başarı ölçütü | Başarısızsa (yedek) | **Sonuç (Faz 0)** |
|---|---|---|---|---|
| G1 **(sert kapı)** | `drm.edid_firmware` + `status=on` çalışma zamanında DP-N'yi açıyor mu? GNOME Ekranlar'da görünüyor mu? vblank geliyor mu (`drm_info`, vblank sayacı)? Sanal sink'te timing generator gerçekten çalışıyor mu? | Monitör görünür, 4 mod listelenir, 60 Hz vblank |  | ✅ GEÇTİ, Yol A (çalışma zamanı). DP-5/DisplayPort-4, vblank 16.712 ms, 5/5 döngü (`status=off` ile). `docs/olcumler/G1-sanal-ekran.md`. Yedekler (kullanılmadı) sırayla: (1) `video=DP-N:e` (açılışta) + RandR on/off. (2) **Donanım dummy plug**: USB-C→DP/HDMI EDID emülatörü (programlanabilir EDID, ~10–20 $). Gerçek sink olduğu için mimari aynen korunur. Tablet o durumda diğer USB 3 portuna (C veya A) takılır. (3) Son çare evdi (MOK imzalı). Bu, CPU kopyası içeren ve kullanıcı onayı gerektiren bir **bozulmuş mod** olur; CLAUDE.md yasağına belgelenmiş tek istisnadır ([belge](docs/olcumler/G1-sanal-ekran.md)) |
| G2 | Konnektör ↔ fiziksel port eşlemesi | Fiziksel porta bağlı olmayan bir DP-N bulunur | En az kullanılan port | ✅ DP-5 seçildi. Tek USB-C portu olduğu için en fazla bir DP fiziksel; harici monitör olmadığından kesin eşleme yapılamadı (belgelendi). `docs/olcumler/G2-konnektor-eslemesi.md` ([belge](docs/olcumler/G2-konnektor-eslemesi.md)) |
| G3 | TearFree on iken DP-N plane FB boyutu, modifier'ı, FB_ID'nin yalnızca hasarda değişmesi | FB = mod boyutu, flip başına yeni FB_ID | XDamage değişiklik sinyali + SRC kırpma | ✅ koşullu. FB 2944×1840 tek düzlem DCC'siz, 2 buffer. Ancak Mutter X11 her karede tam ekran hasar üretiyor: eDP hareketi de DP-5 flip'i tetikliyor, XDamage de ayırt etmiyor → K-05 güncellendi ([belge](docs/olcumler/G3-scanout-fb.md)) |
| G4 | `ffmpeg -f kmsgrab … hwmap=derive_device=vaapi,scale_vaapi=format=nv12 … hevc_vaapi` ile import ve encode | Modifier import edilir, CPU < %5 | EGL import + GL shader dönüşüm (K-04 yedek) | ✅ DRM_PRIME_2 doğrudan import, 1199 kare/20 s, CPU %4.6, EGL gerekmedi ([belge](docs/olcumler/G4-va-import.md)) |
| G5 | VCN4 kare başı encode süresi (HEVC ve AV1, 4 mod) | Native ≤ 8 ms, 2× ≤ 3 ms | Önce kalite ön ayarı "speed". Yetmezse varsayılan mod önce 2208×1380'e, o da yetmezse 1472×920'ye iner (G6 yedeğiyle aynı basamaklar) | ✅ koşullu. Native p95 9.18 ms (varsayılan DPM, 800 MHz) / **4.12 ms** (vclk 2400 MHz); 2× 2.89 / 1.51 ms. Koşul: VCN saat yükseltme (K-08, S07). Varsayılan mod native kalır ([belge](docs/olcumler/G5-encode-suresi.md)) |
| G6 | Idea Tab Pro: `MediaCodecList`, `areSizeAndRateSupported` (4 mod × HEVC/AV1/H.264), `FEATURE_LowLatency`, `getSupportedVendorParameters()`, decode süresi | HEVC 2944×1840@60 destekleniyor, decode ≤ 8 ms | Native modu kaldır, 2208×1380 tavan | ✅ koşullu. 4 mod × 3 codec 60 fps, 0 hata (60+27 koşu). Native HEVC p50 ≈10 / p95 ≈13 ms (hedef aşıldı, KPI bütçesi tutuyor). Düşük modlar belirgin hızlı değil (2208: 8.7/11.8), yani mod düşürme etkili bir yedek değil. Çözücü `.lowlatency` + operating-rate ([belge](docs/olcumler/G6-tablet-cozucu.md)) |
| G7 | adb reverse vs AOA: 250 KB (P-kare tavanı), 1 MB (iyileştirme) ve 2 MB (IDR) burst p50/p99 tek yön gecikme, verim (USB 3 kablo ile). Ayrıca **2 MB IDR aktarılırken kontrol soketindeki imleç mesajı gecikmesi** (64 KB parçalama ile ve parçalamasız) | adb: 250 KB p99 ≤ 5 ms, 2 MB p99 ≤ 30 ms, IDR sırasında imleç p99 ≤ 3 ms | K-12'deki tek seçim ölçütü uygulanır (AOA birincil olabilir)  | ❌ ölçütler USB 2.0'da tutmuyor (adb 256 KB p99 18.7 ms, 2 MB p99 105 ms, imleç p99 85 ms). AOA daha kötü (9.6 MB/s) → **adb birincil**, USB 2 RC profili eklendi, USB 3 tekrarı S13 ([belge](docs/olcumler/G7-tasima.md)) |
| G8 | Renk: full vs limited range doğruluğu (test deseni) | Limited doğru. Full doğruysa full'e geç | Limited'de kal | ✅ ikisi de doğru (SurfaceView). Varsayılan **full**, GLES yolu S09'da doğrulanır ([belge](docs/olcumler/G8-renk-araligi.md)) |
| G9 | 120 Hz panel modu ve `setFrameRate` davranışı | 120 Hz seçilir | 60 Hz | ✅ `preferredDisplayModeId` → SF 120 Hz. Yalnız `setFrameRate(60)` → SF 60 Hz ([belge](docs/olcumler/G9-panel-modu.md)) |
| G10 | HEVC conformance window kırpması 4 modda (özellikle 1380→1392 kırpma, align(h,16)) çözücüde doğru mu | Kenar artefaktı yok | Hizalı kodlama + GLES'te kırpma | ✅ 4 modda dört kenar simetrik, çöp satır yok ([belge](docs/olcumler/G10-kirpma.md)) |
| G11 | radeonsi HEVC: packed SPS başlığı kabul ediliyor mu? Çıktı SPS'inde `sps_max_num_reorder_pics=0`, `sps_max_dec_pic_buffering_minus1=1` ve VUI renk alanları (BT.709) var mı (`ffmpeg -bsf:v trace_headers`)? Etkisi: tablette decode çıkış gecikmesi | SPS ve VUI değerleri çıktıda istenen gibi | Host tarafı SPS NAL değiştirme (K-10) | ✅ packed VPS/SPS/PPS + **packed slice header** ile alanlar aynen yazılıyor (Mesa kaynağı + FFmpeg çıktısı); rewrite gerekmez. Hizalama 64×16, FFmpeg kırpma hatası notu ([belge](docs/olcumler/G11-sps-vui.md)) |
| G12 | radeonsi VA CQP modunda **kare başı QP** değişikliği çalışıyor mu? (VBR yedeği için ayrıca `MaxFrameSize` desteği ölçülür) | Kare başı QP çalışıyor | VBR yedeği (K-10) | ✅ QP 22/30/40 → 82/34/7 KB. VBR yedeği ince ayarsız (20 Mbps hedefe 41 Mbps), MaxFrameSize yaklaşık uygulanıyor ([belge](docs/olcumler/G12-kare-basi-qp.md)) |
| G13 | eDP 144 Hz + DP-N 60 Hz karışık kadans: kaydırma testinde FB_ID aralık dağılımı (16.7 ms'den sapma) | Sapma görsel olarak fark edilmiyor | K-23 kilidinin varsayılanını "açık" yap | ✅ flip p50 16.712 ms; 60 fps videoda tekrar %0.67 (144 Hz) ve %0.44 (60 Hz). K-23 varsayılanı **kapalı** ([belge](docs/olcumler/G13-karisik-kadans.md)) |

**Kapı sırası ve paralel çalışma:**
- G1–G4 geçilmeden **host** kodu yazılmaz.
- **Android istemci** (M1'in tablet yarısı), G6 sonucu geldikten sonra **host'tan bağımsız olarak paralel** geliştirilebilir. Test için ffmpeg ile önceden kaydedilmiş, aynı parametrelerle (B=0, sonsuz GOP) üretilmiş bir HEVC test akışı ve basit bir test göndericisi kullanılır.
- G1 için kernel parametresi ve reboot gerekebilir. Her adım kullanıcı onayıyla yapılır. Geri alma: GRUB menüsünde `e` ile parametre silinir veya `/etc/default/grub` eski haline getirilip `update-grub` çalıştırılır. Zorlanan konnektör eDP'yi etkilemez, yani laptop ekranı her durumda çalışır.

---

## 7. Yol Haritası (ilk final çıktısı: USB ile çalışan sistem)

| Kilometre taşı | İçerik | Bitiş ölçütü |
|---|---|---|
| **M0 Fizibilite** (S01–S04) | G1–G13 deneyleri, EDID üretici betiği | Tüm kapılar geçti veya yedek seçildi, `docs/olcumler/` dolu, karar.md kesinleşti |
| **M1 Uçtan uca iskelet** (S05–S10) | `maya-hostd`: KMS yakalama → VA HEVC (G11/G12 sonucuna göre SPS ve hız kontrolü yolu) → adb TCP. `maya-client`: soket → AMediaCodec → AImageReader → GLES → ekran. Sabit native mod | Tablette canlı masaüstü, 60 fps, gecikme ölçümü çalışıyor |
| **M2 Hasar odaklı akış + geri basınç + imleç** | K-05, K-06, K-14 | Durağan ekranda ~0 trafik, imleç bağımsız hareket ediyor |
| **M3 Tak/çıkar otomasyonu** (S11) | udev, adb cihaz takibi, sanal çıkış açma/kapama, systemd servisi, mod değişikliği, K-23 eDP 60 Hz kilidi seçeneği | Kabloyu tak → monitör gelir, çek → gider, pencereler geri döner |
| **M4 Büyütme** | 4 EDID modu, ölçek filtreleri, pinch-zoom, imleci takip et | 2× modda laptop ile birebir boyut, zoom akıcı |
| **M5 Sağlamlaştırma ve paketleme** | Hata kurtarma (IDR isteği, yeniden bağlanma), uzun süre testi (8 saat), `.deb` + APK, kurulum belgesi | KPI'lar karşılanıyor, temiz kurulumdan çalışıyor |
| M6 (isteğe bağlı) | **S04 kararı:** AOA ⏭ (G7), AV1 ⏭ (G5/G6). Yalnızca doğrudan SurfaceView geçiş modu (S09/S10 ölçümüne bağlı) | Ölçümle kanıtlanmış kazanç |

---

## 8. Riskler ve Yedek Planlar

| Risk | Olasılık | Etki | Yedek |
|---|---|---|---|
| Emüle sink çalışma zamanında oluşmuyor | Orta | Orta | `video=DP-N:e` + RandR on/off (G1) |
| Sanal sink hiç çalışmıyor (vblank yok) | Düşük | Yüksek | Donanım EDID dummy plug: gerçek sink, mimari değişmez (G1) |
| radeonsi özel VUI'yi yazmıyor, MediaTek kare tutuyor | Orta | Orta | Host tarafı SPS değiştirme (G11) |
| Scanout modifier (DCC) VA'ya import edilemiyor | Orta | Orta | EGL import + GL dönüşüm (G4) |
| radeonsi VA'da düşük gecikme modu veya maks. kare boyutu yok | Orta | Düşük | VBR + küçük VBV, gerekirse Mesa ortam değişkenleri ve sürüm güncellemesi |
| Mutter, harici RandR değişikliklerini geri alıyor | Düşük-Orta | Orta | Çıkış yönetimini sysfs `status` ile yapmak (hotplug semantiği, Mutter doğal tepki verir) |
| MediaTek çözücü kare tutuyor (+1–2 kare) | Orta | Orta | SPS `sps_max_num_reorder_pics=0` / `sps_max_dec_pic_buffering_minus1=1`, `vdec-lowlatency`, vendor parametre keşfi (G6, G11) |
| Kablo USB 2.0 hızında | Yüksek (yaygın; **referans durum**) | Düşük | Tasarım USB 2.0'a göre yapıldı (USB 2 profili varsayılan). Ağır hareketli içerikte QP yükselir (geçici bulanıklık), iyileştirme karesi keskinliği geri getirir. Host USB 3'ü algılarsa otomatik büyük tavanlar |
| Kernel/Mesa güncellemesi davranışı değiştiriyor | Düşük | Orta | Faz 0 betikleri regresyon testi olarak saklanır |
| Fiziksel DP/USB-C monitör takılınca konnektör çakışması | Düşük | Düşük | G2'de fiziksel porta bağlı olmayan konnektör seçimi |

---

## 9. Kullanıcıya Kalan / Varsayılan Olarak Benim Verdiğim Kararlar

Bu kararları kullanıcı sormadan verdim. Lütfen kontrol et:

1. **K-03 Büyütme:** Varsayılan **native 2944×1840**. Buna ek olarak (A) GNOME çözünürlük menüsünden kalıcı ölçek (1.33×, 1.5×, 2× modları) ve (B) tablette gerçek detaylı pinch-zoom + imleci takip. *Native modda yazı laptoptakinin yarı boyunda görünür. Kalıcı büyük yazı istersen 2× (1472×920) tek tıkla seçilir. Varsayılanı değiştirmek EDID'de tek satırlık bir değişiklik.*
2. **K-12 Taşıma:** Birincil `adb reverse` (USB hata ayıklama açık olmalı). AOA elendi (G7). **Referans bağlantı USB 2.0** (kullanıcı kararı 2026-11-20); USB 3 otomatik ve opsiyonel.
3. **K-18:** Tablet paneli 120 Hz'te çalışır (daha düşük gecikme). Akış yine 60 fps.
4. **K-07:** Full range (G8 ✅, GLES yolu S09 ✅).
5. **K-01:** DP-5 seçildi (G2).
6. **Tabletten hosta kontrol mesajları** (IDR isteği, istatistik, yetenek bildirimi) gönderilir. Bu bir dokunma veya girdi değildir.
7. **K-23:** Laptop eDP 144 Hz'te kalır. Tablet bağlıyken 60 Hz'e kilitleme bir seçenek olarak sunulur ve varsayılan olarak kapalıdır.
8. **K-10:** Hız kontrolü host tarafında yapılır: CQP modunda kare başı QP seçilir ve P-kare boyutuna tavan konur.

---

## 10. Planlanan Proje Yapısı

```
maya_mirror/
├── CLAUDE.md                  # Proje rehberi (ajanlar için)
├── karar.md                   # Bu belge
├── protocol/
│   ├── maya_proto.h           # Paylaşılan protokol tanımı (host + NDK)
│   └── PROTOCOL.md
├── host/                      # C++20, CMake
│   ├── src/{output,capture,encode,cursor,transport,control,daemon}/
│   ├── tools/edid/            # EDID üretici (Python) + üretilmiş .bin
│   └── packaging/{udev,systemd,grub,polkit,initramfs}/
├── android/                   # Gradle; Kotlin kabuk + C++ NDK çekirdek
│   └── app/src/main/{kotlin,cpp}/
├── spikes/                    # Faz 0 atılacak deneyler (ürün kodu değil)
└── docs/
    └── olcumler/              # Faz 0 ve KPI ölçüm sonuçları
```

---

## 11. Bu Oturumda Yapılanlar (oturum kaydı)

1. **Rol ve kural:** Opus 5.5 orkestra şefi. Tüm alt ajanlar Sonnet 5.5, effort medium (kullanıcı talimatı). Kalıcı hafızaya kaydedildi.
2. **Laptop keşfi (komutlarla doğrulandı):** `lspci`, `xrandr --query/--listproviders/--prop`, `nvidia-smi`, `prime-select`, `glxinfo -B`, `ffmpeg -encoders`, `gst-inspect-1.0`, `lsusb -t`, `/sys/class/drm`, `dpkg` (Mesa/libva/libdrm/Xorg), `mokutil --sb-state`, `/sys/kernel/security/lockdown`, `cvt -r` (timing'ler), PPI hesabı. Bulgular Bölüm 2'de.
3. **Araştırma ajanları (paralel, Sonnet/medium):**
   - A1 Sanal ekran (amdgpu zorlanmış konnektör, EDID, alternatifler, TearFree, X11 ölçekleme)
   - A2 Yakalama ve kodlama (KMS dmabuf, VA-API kopyasız yol, VCN4 vs NVENC, codec, encoder ayarları, örnek projeler: Sunshine, gpu-screen-recorder)
   - A3 USB taşıma ve Android istemci (adb/AOA/tethering, MediaCodec düşük gecikme, render, codec sınırları, Kotlin vs NDK, zoom)
4. **Doğrulama ajanı (Sonnet/medium):** A1–A3'ün kritik iddiaları birincil kaynaklardan doğrulandı:
   - Kernel kaynakları: `fs/debugfs/file.c`, `drm_edid_load.c`, `drm_edid.c`, `drm_sysfs.c`, `amdgpu_dm.c`, `firmware_loader/main.c`
   - Moonlight `MediaCodecHelper.java`
   - scrcpy `develop.md`
   - MediaTek ve Qualcomm ürün sayfaları, Lenovo PSREF, AOSP AOA belgeleri

   Önemli düzeltmeler:
   - debugfs yolu lockdown nedeniyle elendi, `edid_firmware` parametresi yolu seçildi.
   - MediaTek için doğru anahtarın `vdec-lowlatency` olduğu doğrulandı.
   - Tab P12 (Dimensity 7050) HEVC 4K30 ile sınırlı çıktı. Kullanıcı tableti **Idea Tab Pro (Dimensity 8300)** olarak doğrulayınca native 60 Hz uygulanabilir hale geldi.
5. **Kullanıcı girdisi:** Tablet = Lenovo Idea Tab Pro. Büyütmenin biçimi belirtilmedi, bu yüzden K-03'te benim kararım olarak iki katmanlı çözüm yazıldı.
6. **Uygulayıcı kontrolü (Sonnet/medium):** Belgeyi okuyup "planlamak için hâlâ tahmin etmem gereken yerler" ve "teknik çelişkiler" raporlandı. Buna göre yapılan düzeltmeler:
   - Varsayılan mod native yapıldı, çünkü kullanıcı şartı buydu ve büyüteç ancak native'de gerçek detay verir.
   - K-10'da hız kontrolü, kare tavanı ve iyileştirme karesi arasındaki çelişki host tarafı CQP ile giderildi.
   - radeonsi packed-header riskine karşı G11 kapısı ve SPS değiştirme yedeği eklendi.
   - Gecikme hedefleri tek kabul tablosunda birleştirildi (§5).
   - adb çoklama HOL'una karşı 64 KB parçalama ve G7 imleç ölçümü eklendi.
   - Boşta durumda vblank uyanışları kaldırıldı (XDamage bekleme).
   - Karışık yenileme hızı politikası (K-23, G13) eklendi.
   - G1 sert kapı yapıldı ve donanım dummy plug yedeği eklendi.
   - Android istemcinin paralel geliştirilmesi ve reboot/geri alma adımları netleştirildi.
7. **Çıktılar:** `karar.md` (bu belge) ve `CLAUDE.md`.

---

## 12. Kaynaklar

- Linux kernel (torvalds/linux master):
  - `drivers/gpu/drm/amd/display/amdgpu_dm/amdgpu_dm.c` (`amdgpu_dm_emulated_link_detect`)
  - `drivers/gpu/drm/drm_edid_load.c` (`edid_firmware`, 0644)
  - `drivers/gpu/drm/drm_sysfs.c` (`status_store`)
  - `fs/debugfs/file.c` (`debugfs_locked_down`)
  - `drivers/base/firmware_loader/main.c`
- Moonlight Android, `MediaCodecHelper.java`: https://github.com/moonlight-stream/moonlight-android
- scrcpy geliştirici belgesi: https://github.com/Genymobile/scrcpy/blob/master/doc/develop.md
- Sunshine (KMS + VAAPI referansı): https://github.com/LizardByte/Sunshine
- MediaTek Dimensity 8300: https://www.mediatek.com/products/tablets/mediatek-dimensity-8300
- Lenovo Idea Tab Pro PSREF: https://psref.lenovo.com/syspool/Sys/PDF/Lenovo_Tablets/Idea_Tab_Pro/Idea_Tab_Pro_Spec.PDF
- AOSP AOA 2.0: https://source.android.com/docs/core/interaction/accessories/aoa2
- Android MediaCodec / VideoCapabilities / Surface.setFrameRate: https://developer.android.com/reference/android/media/MediaCodec
- edid-generator: https://github.com/akatrevorjay/edid-generator

---

## 13. Değişiklik Kaydı

Kararlarda yapılan her değişiklik buraya yazılır: tarih, K-xx, ne değişti, neden, hangi oturumlar etkilendi.

| Tarih | Madde | Değişiklik | Gerekçe | Etkilenen oturumlar |
|---|---|---|---|---|
| 2026-11-19 | K-03, K-02 | Varsayılan mod 1472×920 → **2944×1840 native** | Kullanıcı şartı "tablet çözünürlüğüne uygun"; zoom'da daha fazla gerçek ayrıntı | Tümü |
| 2026-11-19 | K-10 | Hız kontrolü VBR → **host tarafı CQP** (VBR yedek). MaxFrameSize yalnızca VBR'de | RC, tavan ve iyileştirme karesi çelişkisinin giderilmesi | S02, S07 |
| 2026-11-19 | K-10, G11 | H.264 terimleri (`max_num_reorder_frames`, `max_dec_frame_buffering`) → HEVC SPS alanları `sps_max_num_reorder_pics=0`, `sps_max_dec_pic_buffering_minus1=1` | Teknik doğruluk | S02, S07 |
| 2026-11-19 | K-05, K-06, §3.1 | Boşta XDamage bekleme. İmleç yalnızca XI2 olaylarıyla | Boşta sıfır uyanış | S06, S08 |
| 2026-11-19 | K-12, G7 | Ölçüm boyutları 250 KB / 1 MB / 2 MB. Tek AOA seçim ölçütü | Kare tavanlarıyla tutarlılık | S04 |
| 2026-11-19 | K-18 | 120 Hz seçimi `preferredDisplayModeId` ile. `setFrameRate(60)` yalnızca ipucu | API davranışı | S03, S09 |
| 2026-11-19 | K-09, G10 | 1380 yüksekliği MinCb katı değil → 1384 + kırpma. G10 dört modu kapsar | Teknik doğruluk | S02, S03, S07 |
| 2026-11-19 | §3.2, §5 | KPI ölçüm sonu `eglSwapBuffers` dönüşü. SF/panel ve Mutter KPI dışı, ayrı raporlanır | Bütçe ile KPI tutarlılığı | S10, S13 |
| 2026-11-19 | K-01, K-21 | `card2` sabit yazılmaz, AMD kart dinamik bulunur | Kart numarası açılışta değişebilir | S01, S06, S11 |
| 2026-11-19 | K-13 | Başlık alanı `magic_len` → `type_len` | İsim doğruluğu | S05 |
| 2026-11-19 | K-23, M3 | eDP 60 Hz kilidi M3'e (S11) bağlandı | Kilometre taşı kapsamı | S11 |
| 2026-11-19 | K-01, K-20, G1, G2 | **S01 sonucu:** konnektör DP-5 / DisplayPort-4. Yol A (çalışma zamanı, reboot yok) çalışıyor. Kapatma `status=off` (detect değil). Kalıcılık için `maya-edid.service` önerisi. Sistematik −%0.19 pixel-clock sapması | G1/G2 ölçümleri | S06, S11, S14 |
| 2026-11-19 | K-02 | EDID: 640×480 (VIC1) + VCDB + underscan, yatay aralık 30–120 kHz, üretici `MYA` → `MMR` | `edid-decode --check` PASS; MYA kayıtlı bir firma | S12, S14 |
| 2026-11-19 | K-04, K-05, K-08, K-09, K-10, K-23, §3.2, G3/G4/G5/G11/G12/G13 | **S02 sonuçları:** VA doğrudan import (EGL yok, TearFree on zorunlu). Mutter X11 tam ekran hasarı nedeniyle FB_ID/XDamage DP-5'i ayırt etmiyor; aynı kareler kodlanıp gönderilir (117 B), opsiyonel GPU karo-farkı S13'te. VCN süresi saate bağlı (9.1 → 3.8 ms), saat yükseltme mekanizması S07'de. SPS yolu packed + **slice header** (rewrite yok). Hizalama 64×16. RC CQP host. Kalite kademesi yok. K-23 kapalı | G3–G13 ölçümleri | S06, S07, S08, S13 |
| 2026-11-19 | K-07, K-09, K-16, K-18, §2, §3.2, G6/G8/G9/G10 | **S03 sonuçları:** HEVC birincil kaldı (AV1 kazancı yok; H.264 çözmede ≈1.7 ms hızlı ama ≈2× bit). Çözücü `c2.mtk.hevc.decoder.lowlatency` + operating-rate (asıl etki). Native decode ≈10/13 ms. Renk varsayılanı **full range** (GLES yolu S09'da doğrulanacak). 120 Hz `preferredDisplayModeId` ile doğrulandı. Kırpma doğru. Android 16 / API 36 | G6–G10 ölçümleri | S07, S09, S13 |
| 2026-11-19 | K-12, K-10, §3.2, §6, G7 | **S04 sonuçları (USB 2.0):** adb 24.7 MB/s, AOA 9.6 MB/s → **adb birincil**, AOA elendi (`f_accessory`: 16 KiB mesaj semantiği, `available()` EINVAL, reset gereksinimi). adb'de imleç video FIFO'sunda bekliyor → **bağlantı hızına duyarlı RC profili** (USB 2: P ≤ 96 KB×r, IDR ≤ 384 KB, iyileştirme ≤ 192 KB, hedef max(10, 20r) Mbps). USB 3 tekrarı S13'te | G7 ölçümleri | S07, S08, S11, S13, S15 |
| 2026-11-19 | Tümü (§6, §3.2, lejant) | **FAZ 0 KAPANIŞI:** G1–G13 sonuçlandı (§6 Sonuç sütunu). Tüm Faz 0 etiketleri DOĞRULANDI veya YEDEK SEÇİLDİ oldu. Açık kalan 2 ölçüm [ÖLÇÜLECEK: S09] (GLES geçişi). Gecikme bütçesi ölçülen aşamalardan: native p50 ≈17/22 ms (VCN saati yüksek/varsayılan). S15 kapsamı: yalnızca SurfaceView geçiş modu (koşullu) | S01–S04 | S05–S15 |
| 2026-11-20 | K-10, K-12, §0/§3 diyagram, §5, §8, §9 | **USB 2.0 referans bağlantı (kullanıcı kararı):** Ürün USB 3 olmadan, herhangi bir kabloyla final olacak. USB 2 RC profili varsayılan ve KPI'lar USB 2'de ölçülür. USB 3 profili otomatik ama doğrulanmamış bonus. USB 2'de uyarı yerine bilgi notu. S13'teki USB 3 tekrarı opsiyonel. Gerekçe: kullanıcıda USB 3 kablo yok, GitHub topluluğunun çoğunda da yok; G7'ye göre USB 2 bant genişliği (24.7 MB/s) ve gecikme bütçesi yeterli | Kullanıcı + G7 | S10, S11, S13, S14 |
| 2026-11-26 | K-02, K-03 | Kullanıcı geri bildirimi: native %100 okunması zor, %200 büyük → varsayılan mod S12'de ölçümle yeniden değerlendirilecek. Aynı gün güncelleme: hedef %125–133 → adaylar 2208×1380 ve yeni 2352×1472 (EDID'e eklenecek); 1960×1224 aday değil. Karar henüz değişmedi | Tablette ilk uçtan uca izleme (S09): ≈%150 ara ölçek isteniyor | S11, S12, S13 |
| 2026-11-26 | K-07, K-14, K-16 | S09 bulguları: c2.mtk `onOutput` içinde `releaseOutputBuffer` kilitleniyor → bırakma decoder iş parçacığında; c2.mtk bozulmayı gizliyor; K-07 GLES yolunda doğrulandı (karar değişmedi) | Cihaz ölçümü (`docs/olcumler/S09-android-istemci.md`) | S10, S13 |
| 2026-12-03 | K-08 | **VCN saat yükseltme: stable pstate `MIN_SCLK` (yedek `STANDARD`), `PEAK` kullanılmaz.** PEAK 35–40 W çekiyor ve APU ortak güç bütçesi yüzünden CPU'yu aralıklı ≈8× yavaşlatıyor; MIN_SCLK aynı VCN hızını (vclk 2400 MHz) ≈19–21 W'ta veriyor. Gerçek ekranda PEAK native p95 4.37 ms / CPU %6.27, boost yok 8.97 ms / %1.10. Geçiş (11–16 ms ioctl) Governor'ın yardımcı iş parçacığında, 2 s bırakma histerezisiyle | [S07 pstate ölçümü](docs/olcumler/S07-pstate-olcum.md), `docs/olcumler/ekler/s07/` | S07, S08, S13 |
| 2026-12-13 | K-10, K-12 | **USB 3 kablo geliyor; referans USB 2.0 kalır.** Kullanıcı USB-C↔USB-C USB 3 kablo alıyor. Geliştirme ve KPI ölçümleri USB 2.0 ile sürer. Kablo gelince S13 [6b] USB 3 tekrarı zorunlu yapılır; USB 3 profili ölçülüp ayarlanır, "doğrulanmamış" etiketi kalkar. Final hedef: iki profil de ölçülmüş, kabloya göre otomatik seçim | Kullanıcı | S13, S14 |
| 2026-12-13 | K-01, K-11 | **Sanal çıkış Mutter DisplayConfig D-Bus ile açılır/kapatılır; tek yoklama; 5 s bekleme; vblank isteği 100 ms'de yenilenir.** Ölçümler: sysfs `on` X'e bildirilmiyor (tek RandR yoklaması gerekli, ~2 s). Mutter monitörü her zaman kendisi açmıyor. Arkadan yapılan RandR değişikliği dpms=Off bırakıyor ve GNOME Shell'i bozuyor (2026-12-13 olayı). Modeset vblank sayacını sıçratıyor, bekleyen istek kayboluyor; yenileme ile vblank ~0,4 s'de canlı. Host'a `gio-2.0` eklendi (kurulu, sistem değişikliği yok) | [S08 bulguları](docs/olcumler/S08-hw-bulgular.md), spike D/E/F2/G | S08, S11, S12 |
| 2026-12-22 | K-01 | **vblank bekçisi 100 ms → 50 ms, ölümcül sınır süre olarak ~1 s; başarısız akıştan sonra artan geri çekilme (5–60 s).** Tablet koşusunda 130 s'de 8 kayıp vblank olayı görüldü, her biri 100–200 ms donma yarattı (yalnızca hafifletme; kök neden S10). Geri çekilme, forced çıkışın sınırsız aç/kapa döngüsünü önler | S08 son inceleme (I3, I5) | S08, S10 |
