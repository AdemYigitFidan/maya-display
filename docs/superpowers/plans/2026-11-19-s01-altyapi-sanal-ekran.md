# S01 — Repo Altyapısı + EDID Üretici + Sanal Ekran Fizibilitesi: Uygulama Planı

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking. Subagents: `model: sonnet`, `effort: medium`.

**Hedef:** AMD 780M'nin boş bir DP konnektörünün, tablet EDID'iyle GNOME'un gerçek monitör olarak gördüğü ve gerçek 60 Hz vblank üreten bir sanal ekrana dönüştürülebildiğini kanıtlamak (G1, G2). Repo altyapısını ve EDID üreticisini kurmak.

**Mimari:** karar.md K-01 ve K-02. EDID firmware dosyası `drm.edid_firmware` parametresiyle yüklenir. Konnektör sysfs `status=on` ile zorlanır. amdgpu_dm emüle sink oluşturur.

**Teknoloji:** Python 3.12 stdlib + pytest 7.4 (EDID), C11 + libdrm 2.4.125 (vblank spike), `edid-decode`, `modetest`, `drm_info`, xrandr.

**Spec:** `/karar.md` (K-01, K-02, K-21, §6 G1/G2), `/sessions/S01-altyapi-ve-sanal-ekran-fizibilitesi.txt`

## Global Kısıtlar
- `card2` hiçbir dosyaya sabit yazılmaz. AMD kartı `/sys/class/drm/card*/device/vendor == 0x1002` ile bulunur.
- debugfs'e yazılmaz. DKMS/evdi yok. Secure Boot'a dokunulmaz. `/etc/default/grub` doğrudan düzenlenmez; drop-in `/etc/default/grub.d/maya-mirror.cfg` kullanılır.
- Her sudo, sysfs, firmware veya GRUB adımı kullanıcı onayıyla yapılır ve geri alma adımı yazılır.
- Spike kodu yalnızca `spikes/S01-*/` altında durur.
- Modlar ve timing'ler karar.md K-02'den aynen alınır (aşağıda Görev 3'te).

## Bu laptopta bilinenler (keşif, 2026-11-19)
- HP Victus 16-s1xxx. AMD = card2 (`0000:05:00.0`), NVIDIA = card1 (HDMI-A-1).
- AMD konnektörleri DP-1…DP-5 hepsi disconnected, eDP-1 connected. Tek Type-C portu var (`typec/port0`). Bu yüzden DP-1…5'ten en fazla biri fiziksel porta (USB-C alt-mode) bağlı, diğerleri kablosuz.
- `/sys/module/drm/parameters/edid_firmware` izinleri 0644, şu an boş.
- Kullanıcı `video` grubunda değil (S06/S11'de ele alınacak; S01'de sudo kullanılır).
- `edid-decode`, `libdrm-tests`, `drm-info` kurulu değil, depoda mevcut.

## İnceleme Odağı
1. EDID'deki 4 modun kernel tarafından kabul edilmesi. Bir DTD'nin pixel clock'u veya kodlaması hatalıysa mod sessizce düşer. Test: `edid-decode` 4 DTD'yi listeler; G1'de `xrandr` 4 modu gösterir.
2. Kart veya konnektör adının yanlış eşleşmesi (`edid_firmware` önek eşleşmesi: "DP-1" "DP-10"'u da yakalar). Test: G1 belgesinde yalnızca seçilen konnektörün EDID aldığı gösterilir.
3. `status=on` sonrası emüle sink oluşmaması (K-01 açık riski). Test: G1 Yol A kontrolleri. Başarısızsa Yol B/C.
4. Sanal çıkış açıkken oturumun bitmesi (pencereler görünmez monitörde kalır). Test: Görev 7 kapanış kontrolü.
5. Tekrarlanan on/off sonrası mod listesinin kaybolması. Test: 5 döngü.

---

### Görev 1: Repo altyapısı

**Dosyalar:**
- Oluştur: `.gitignore`, `README.md`, `spikes/.gitkeep`, `docs/olcumler/.gitkeep`, `host/tools/edid/.gitkeep`

- [ ] **Adım 1:** `git init -b main` (kullanıcı onayı alındı). `git config user.name` ve `user.email` mevcut değerlerini kullan, değiştirme.
- [ ] **Adım 2:** `.gitignore`'u S01.txt [2]'deki listeyle yaz, ek olarak `!docs/olcumler/test-akislari/README.md` istisnasını ekle.
- [ ] **Adım 3:** `README.md` yaz (10–15 satır: amaç, `karar.md` / `sessions/planlama.md` / `sessions/ilerleme.md` bağlantıları, durum "Faz 0 / S01").
- [ ] **Adım 4:** `.gitkeep` dosyalarını oluştur.
- [ ] **Adım 5:** Doğrula: `git status --short` yalnızca beklenen dosyaları gösterir.
- [ ] **Adım 6:** Commit
```bash
git add -A && git commit -m "chore: initial project docs and planning" -m "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"
```

### Görev 2: Araç kurulumu (onaylı)

- [ ] **Adım 1:** Komut ve geri alma yolunu göster, onay al: `sudo apt install -y edid-decode libdrm-tests drm-info`. Geri alma: `sudo apt remove edid-decode libdrm-tests drm-info`.
- [ ] **Adım 2:** Doğrula: `edid-decode --help | head -1; modetest -h 2>&1 | head -1; drm_info -h 2>&1 | head -1` → üçü de çalışır.

### Görev 3: EDID üretici (TDD)

**Dosyalar:**
- Oluştur: `host/tools/edid/gen_edid.py`, `host/tools/edid/test_gen_edid.py`, `host/tools/edid/maya-ideatabpro.bin` (üretilen)

**Ara yüzler:**
- Üretir:
  - `Mode` (frozen dataclass): `pclk_khz:int, h_active, h_sync_start, h_sync_end, h_total, v_active, v_sync_start, v_sync_end, v_total:int, hsync_pos:bool=True, vsync_pos:bool=False`
  - `MODES: tuple[Mode, ...]` (sıra: 2944, 2208, 1960, 1472)
  - `build_dtd(mode, size_mm) -> bytes`
  - `build_base_block(modes, name, size_mm) -> bytes`
  - `build_cta_block(modes, size_mm) -> bytes`
  - `build_edid() -> bytes`
  - CLI `-o PATH`
- Sonraki kullanıcılar: S14 paketleme (`.bin`), S12 mod doğrulaması.

Sabit değerler:

| Mod | pclk (kHz) | h: active / ss / se / total | v: active / ss / se / total |
|---|---|---|---|
| 2944x1840 | 352250 | 2944 / 2992 / 3024 / 3104 | 1840 / 1843 / 1849 / 1893 |
| 2208x1380 | 201500 | 2208 / 2256 / 2288 / 2368 | 1380 / 1383 / 1389 / 1420 |
| 1960x1224 | 160000 | 1960 / 2008 / 2040 / 2120 | 1224 / 1227 / 1237 / 1259 |
| 1472x920 | 92500 | 1472 / 1520 / 1552 / 1632 | 920 / 923 / 929 / 947 |

Diğer sabitler:
- Boyut: 274×171 mm (temel blokta 27×17 cm)
- İsim: `MAYA-IDEATAB`
- Üretici kodu: `MYA`
- Ürün kodu: `0x0001`
- EDID 1.4
- Dijital giriş, 8 bpc, DisplayPort arabirimi (byte 20 = `0xA5`)
- Range Limits: dikey 56–61 Hz, yatay 50–120 kHz, maksimum 360 MHz

- [ ] **Adım 1: Başarısız testleri yaz** (`test_gen_edid.py`):
```python
import shutil, subprocess, pytest
from gen_edid import build_edid, build_dtd, MODES

def test_length_and_checksums():
    e = build_edid()
    assert len(e) == 256
    assert sum(e[0:128]) % 256 == 0 and sum(e[128:256]) % 256 == 0

def test_header_and_extension_count():
    e = build_edid()
    assert e[0:8] == bytes([0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0])
    assert e[126] == 1
    assert e[20] & 0x80  # digital input

def test_dtd1_is_native_mode():
    d = build_edid()[54:72]
    assert int.from_bytes(d[0:2], "little") == 35225
    assert d[2] | ((d[4] & 0xF0) << 4) == 2944   # h active
    assert d[3] | ((d[4] & 0x0F) << 8) == 160    # h blank
    assert d[5] | ((d[7] & 0xF0) << 4) == 1840   # v active
    assert d[6] | ((d[7] & 0x0F) << 8) == 53     # v blank

def test_name_descriptor():
    e = build_edid()
    descs = [e[54 + 18*i: 72 + 18*i] for i in range(4)]
    names = [d[5:18].split(b"\n")[0] for d in descs if d[0:3] == b"\0\0\0" and d[3] == 0xFC]
    assert names == [b"MAYA-IDEATAB"]

def test_cta_block_has_two_dtds():
    c = build_edid()[128:256]
    assert c[0] == 0x02
    dtd_off = c[2]
    dtds = [c[dtd_off + 18*i: dtd_off + 18*(i+1)] for i in range(2)]
    assert all(int.from_bytes(d[0:2], "little") != 0 for d in dtds)

def test_dtd_roundtrip_all_modes():
    for m in MODES:
        d = build_dtd(m, (274, 171))
        assert len(d) == 18
        assert int.from_bytes(d[0:2], "little") * 10 == m.pclk_khz

@pytest.mark.skipif(shutil.which("edid-decode") is None, reason="edid-decode missing")
def test_edid_decode_check(tmp_path):
    p = tmp_path / "e.bin"; p.write_bytes(build_edid())
    r = subprocess.run(["edid-decode", "--check", str(p)], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
```
- [ ] **Adım 2:** `cd host/tools/edid && python3 -m pytest -q` → FAIL (`ModuleNotFoundError: gen_edid`).
- [ ] **Adım 3:** `gen_edid.py`'yi uygula. DTD kodlaması VESA E-EDID 1.4 §3.10.2'ye göre: front porch = ss − active, sync = se − ss, blank = total − active. Bayrak baytı `0x18 | (vsync_pos<<2) | (hsync_pos<<1)` (dijital ayrı senkron). Range Limits descriptor'ı `0xFD`, isim `0xFC`. CTA: `c[1]=3`, `c[2]=4` (veri bloğu yok), `c[3]=0x00`, DTD'ler offset 4'ten başlar, kalan bayt 0, son bayt checksum.
- [ ] **Adım 4:** `python3 -m pytest -q` → tümü PASS. `edid-decode --check` testi de geçer (Görev 2 sonrası).
- [ ] **Adım 5:** `python3 gen_edid.py -o maya-ideatabpro.bin && edid-decode --check maya-ideatabpro.bin` → hata yok, 4 DTD. Çıktıyı G1 belgesine taşımak için sakla.
- [ ] **Adım 6:** Commit `feat(edid): add EDID generator for tablet virtual monitor` (+ Co-Authored-By satırı).

### Görev 4: G2 — Konnektör eşlemesi

**Dosyalar:**
- Oluştur: `docs/olcumler/G2-konnektor-eslemesi.md`

- [ ] **Adım 1:** `modetest -M amdgpu -c`, `drm_info` çıktılarını kaydet (konnektör → olası encoder/CRTC).
- [ ] **Adım 2:** Kullanıcının harici monitörü veya USB-C→DP/HDMI kablosu varsa: USB-C portuna monitör tak → `cat /sys/class/drm/card*-DP-*/status` → connected olan konnektör = USB-C alt-mode. HDMI zaten NVIDIA'da (card1-HDMI-A-1).
- [ ] **Adım 3:** Monitör yoksa: tek Type-C portu olduğu için en fazla bir DP fiziksel. Varsayılan aday en yüksek numaralı DP-5. Belirsizliği belgeye yaz. G1'de Type-C'ye tablet takılıyken bile çakışma olmayacağını kontrol et (tablet DP sink değildir).
- [ ] **Adım 4:** Belgeyi yaz: tablo (konnektör, fiziksel port, kanıt), seçim ve gerekçe.

### Görev 5: G1 — vblank prob spike'ı

**Dosyalar:**
- Oluştur: `spikes/S01-vblank/vblank_probe.c`, `spikes/S01-vblank/README.md`

**Ara yüzler:**
- CLI: `vblank_probe <connector_name> [count=600]`
- Çıktı: `crtc_id`, `crtc_index`, `count`, `mean_ms`, `std_ms`, `min_ms`, `max_ms`
- Çıkış kodu: 0 = ok, 2 = konnektör bulunamadı veya CRTC yok

- [ ] **Adım 1:** Uygula:
  - AMD kartı vendor ile bul ve `/dev/dri/cardX`'i aç.
  - `drmModeGetResources` → konnektör adı `"%s-%u" % (type_name, type_id)` eşleşmesi → `encoder_id` → `crtc_id` → resources içindeki CRTC index.
  - `drmWaitVBlank` (`DRM_VBLANK_RELATIVE`, index > 1 ise `(index << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK`; index 1 ise `DRM_VBLANK_SECONDARY`).
  - Sequence ve zaman damgası farkları üzerinden istatistik.
- [ ] **Adım 2:** Derleme: `gcc -O2 -Wall -o build/vblank_probe vblank_probe.c $(pkg-config --cflags --libs libdrm) -lm` → uyarısız.
- [ ] **Adım 3:** Duman testi: `./build/vblank_probe eDP-1 120` → mean ≈ 6.94 ms (144 Hz). Bu, prob doğruluğunun kanıtıdır.

### Görev 6: G1 — Yol A (çalışma zamanı), gerekirse Yol B/C

**Dosyalar:**
- Oluştur: `docs/olcumler/G1-sanal-ekran.md`
- Sistem: `/lib/firmware/edid/maya-ideatabpro.bin` (A, B, C), `/etc/default/grub.d/maya-mirror.cfg` + `/etc/initramfs-tools/hooks/maya-edid` (yalnızca B/C)

- [ ] **Adım 1 (onay):**
  - `sudo install -D -m644 host/tools/edid/maya-ideatabpro.bin /lib/firmware/edid/maya-ideatabpro.bin`
  - Geri alma: `sudo rm /lib/firmware/edid/maya-ideatabpro.bin`
- [ ] **Adım 2 (onay):**
  - `echo 'DP-N:edid/maya-ideatabpro.bin' | sudo tee /sys/module/drm/parameters/edid_firmware`
  - Geri alma: `echo '' | sudo tee …`
- [ ] **Adım 3 (onay):**
  - `echo on | sudo tee /sys/class/drm/cardX-DP-N/status`
  - Geri alma: `echo detect | sudo tee …`
- [ ] **Adım 4:** Kontroller (hepsi kanıt olarak belgeye):
  - `cat /sys/class/drm/cardX-DP-N/status` → `connected`
  - `cat /sys/class/drm/cardX-DP-N/modes` → 4 mod
  - `xrandr --query` → DisplayPort-(N-1) connected, 4 mod
  - `xrandr --verbose | grep -A20 DisplayPort-(N-1)` → EDID hex, `edid-decode` ile isim MAYA-IDEATAB
- [ ] **Adım 5:** `xrandr --output DisplayPort-(N-1) --mode 2944x1840 --right-of eDP` → kullanıcı GNOME Ayarlar > Ekranlar'da monitörü görür (teyit).
- [ ] **Adım 6:** `sudo ./spikes/S01-vblank/build/vblank_probe DP-N 600` → mean 16.67 ± 0.1 ms, std < 0.2 ms.
- [ ] **Adım 7:** 5 kez döngü:
  - `xrandr --output … --off` → `echo detect | sudo tee …/status` → çıkış kayboldu mu?
  - `echo on | sudo tee …/status` → 4 mod geri geldi mi, `xrandr --output … --auto --right-of eDP` çalışıyor mu?
  - Her döngü sonucunu tabloya yaz.
- [ ] **Adım 8 (yalnızca A başarısızsa):** Yol B → Yol C, S01.txt [7]'deki gibi. Reboot öncesi ilerleme.md'ye `⏸ REBOOT BEKLİYOR`.
- [ ] **Adım 9:** Belgeyi yaz: denenen yollar, tam komutlar, çıktılar, vblank, döngü tablosu, sonuç (GEÇTİ / BAŞARISIZ), geri alma.

### Görev 7: Karar güncellemesi ve kapanış

**Dosyalar:**
- Değiştir: `karar.md` (K-01, §6 G1/G2, §13), `sessions/planlama.md` (§3.2 konnektör satırı), `sessions/ilerleme.md`

- [ ] **Adım 1:** K-01'e yaz:
  - seçilen konnektör (DRM + xrandr adı)
  - çalışan yol
  - kernel parametreleri (varsa)
  - G1'le doğrulanan [FAZ-0 TESTİ] etiketlerini güncelle
  - §6 tablosuna sonuç notu, §13'e satır
- [ ] **Adım 2:** planlama.md §3.2 "Seçilen DP konnektörü" değerini yaz.
- [ ] **Adım 3:** Sanal çıkışı kapat (`xrandr --off` + `status=detect`). `xrandr --listmonitors` → yalnızca eDP.
- [ ] **Adım 4:** ilerleme.md:
  - S01 ✅ veya ⛔
  - Kalıcı Bilgiler: konnektör, yol, parametreler, apt paketleri
  - Oturum kaydı ve sistemde kalanlar + geri alma
  - Not: `edid_firmware` parametresi reboot'ta sıfırlanır; firmware dosyası kalır.
- [ ] **Adım 5:** Commit `docs(s01): record G1/G2 feasibility results` (+ Co-Authored-By satırı).
