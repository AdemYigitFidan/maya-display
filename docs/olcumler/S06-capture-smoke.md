# S06 — Sanal çıkış + KMS plane yakalama + kare saati (donanım doğrulaması)

- **Tarih:** 2026-11-26
- **Oturum:** S06
- **Commit:** `c716b92` (son düzeltme dalgası), testler `host/tests/hw/`
- **Ortam:** kernel 7.0.0-43, Mesa 25.2.8, GNOME 46 X11, amdgpu (card2, dinamik bulunur). Sanal çıkış DP-5 / DisplayPort-4, **2944×1840@59.95**, TearFree on. eDP 1920×1080@144.
- **Ön koşullar (geliştirme ortamı):**
  - `edid_firmware=DP-5:edid/maya-ideatabpro.bin` (çalışma zamanında, reboot'ta sıfırlanır; kalıcılık S11).
  - Kullanıcı `video` grubunda, udev taslak kuralı `/etc/udev/rules.d/70-maya-mirror.rules` kurulu (`status` dosyası `root:video`, `g+w`).
  - `host/scripts/dev-setcap.sh host/build/debug/tests/hw` (`cap_sys_admin,cap_sys_nice=ep`; her derlemede tekrar).
- **Komut:** `cd host && sg video -c 'timeout 420 ctest --preset debug-hw --output-on-failure -V'` (debug preset: ASan/UBSan açık, LSan kapalı: setcap'li süreç dumpable değil).
- **Ham loglar:** `docs/olcumler/ekler/s06/hw-final.log` (son koşu), `hw-run3.log`, `smoke-static.log`.

## Sonuç: ✅ GEÇTİ (7/7)

| Çıkış ölçütü | Hedef | Ölçülen |
|---|---|---|
| Durağan ekranda boşta uyanış (10 s) | `wakeups_idle == 0` | **0** (`wakeups_total=0`, `damage_events=0`, `vblanks=0`) |
| Kaydırmada FB/s (10 s, xterm `yes`) | 58.0–60.5 | **59.91** (`frames_captured=599`, `capture_errors=0`, `vblanks=600`, `damage_events=600`) |
| Benzersiz FB (TearFree on) | 2 | **2** |
| FB boyutu = mod (TearFree on) | 2944×1840, 1 düzlem | ✅ XR24 `0x34325258`, modifier `0x0200000010401b04` |
| TearFree off → çok düzlemli DCC FB | reddedilmeli | ✅ `ENOTSUP` (modifier `0x200000010437b04`) |
| Sızıntı (1000 yakalama, her turda GetFB2 + PrimeHandleToFD) | fd ±2 | fd **9 → 9**, GEM handle en fazla **1** |
| VirtualOutput enable/disable | 5 döngü | ✅ (1.69 s) |
| Kapatılırken yakalama | çökmeden `Err` | ✅ |
| Test sonrası çıkış | kapalı | `disconnected` |

## Bulgular

1. **Boşta maliyet sıfır (K-05).** Masaüstünün tamamı durağanken döngü 10 s boyunca hiç uyanmadı. Mutter X11 tam ekran hasar ürettiği için "boşta" ancak **tüm masaüstü** durağanken mümkün (G3). Ölçüm sırasında Claude CLI'ın dönen göstergesi veya odaklı bir terminalin yanıp sönen imleci hasar üretir ve pacer'ı Aktif tutar (koşu 3: "desktop never settles"). Ölçüm bu yüzden boş bir çalışma alanında yapıldı.
2. **Kaydırmada her vblank'te bir FB değişimi** (59.91/s, vblank 16.712 ms). Hasar olayı kare başına bir (R1: her olayda `subtract`).
3. **TearFree on: 2 dönen buffer, tek düzlem, DCC yok** (G3 ile aynı). TearFree off/auto: ortak 4864×1840, DCC'li çok düzlemli FB. Desteklenmez ve hata verir.
4. **EDID uyarısı:** `edid_firmware` boşken çıkış yalnızca 640×480 (emüle sink yedeği) ile açılıyor. hw testleri artık bu durumda net mesajla başarısız oluyor. Kalıcı çözüm S11'de.
5. **LSan + setcap:** dosya yetkili süreç dumpable olmadığından LeakSanitizer çalışamıyor. hw ikililerine `detect_leaks=0` derleme anında gömüldü. fd/GEM sızıntısı ayrı testle ölçülüyor.
