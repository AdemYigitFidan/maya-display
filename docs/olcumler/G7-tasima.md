# G7 — USB Taşıma: adb reverse vs AOA

- **Tarih:** 2026-11-19
- **Oturum:** S04
- **Bağlantı:** **USB 2.0, 480 Mbps (High-Speed).**
  - Kullanıcının iki kablosu (C-C ve A-C) da USB 2.0. A-C kablo laptopun USB-A portunda (bus 1; eşi SuperSpeed bus 2 boşta).
  - Tablet MTP modunda da 480 Mbps kaldı, yani kısıt kabloda. Kullanıcı USB 3 kablo alacak. **Bu ölçüm USB 3 ile tekrarlanacak** (aynı betikler, ≈15 dk).
- **Cihazlar:** host HP Victus 16 / kernel 7.0 / libusb 1.0.27. Tablet TB373FU / Android 16. adb 37.0.1.
- **Araçlar:**
  - `spikes/S04-transport/host/tbench` (C++20)
  - `spikes/S04-transport/android` (`dev.mayamirror.bench`)
  - ham sonuçlar: `spikes/S04-transport/host/results/` (yerel, gitignore) ve özet loglar `docs/olcumler/ekler/G7-adb-run.log`, `G7-aoa-run.log`
- **Sonuç:** ❌ **Ölçütler USB 2.0'da fizik gereği tutmuyor** (her iki taşıma için). K-12 tek seçim ölçütüne göre **adb birincil** (AOA hiçbir ölçütü karşılamıyor, adb'den daha kötü). **Ek karar:** bağlantı hızına duyarlı hız kontrolü profili (aşağıda).

## Sonuçlar (µs → ms, 500 örnek; RTT 1000; imleç 100 × 2 MB IDR)

| Metrik | adb, 64 KB parça | adb, tek yazma | AOA, 64 KB parça | AOA, tek yazma |
|---|---|---|---|---|
| Küçük mesaj RTT p50 / p99 | 1.68 / 8.18 | 1.36 / 6.65 | **0.20 / 1.15** | 1.15 / 55.8 |
| 256 KB p50 / p99 | **11.6 / 18.7** | 11.5 / 16.8 | 19.3 / 98.2 | 18.2 / 164 |
| 1 MB p50 / p99 | **39.6 / 44.8** | 39.9 / 47.3 | 94.5 / 354 | 85.3 / 297 |
| 2 MB p50 / p99 | **94.5 / 105** | 91.4 / 99.0 | 207 / 492 | 189 / 461 |
| Verim (30 s, 2 MB, 4 uçuşta) | **24.7 MB/s** | 24.2 MB/s | 9.6 MB/s | 10.2 MB/s |
| IDR sırasında imleç p50 / p99 | 41.4 / 84.5 | 42.1 / 85.1 | **6.0 / 87.7** | 122 / 407 |
| Boşta imleç p50 / p99 | 3.9 / 59.7 | 4.1 / 60.5 | 1.3 / 49.2 | 1.7 / 51.5 |
| Host CPU | %1.3–4 | %1–2.5 | %1–5 | %0.7–5.5 |

- **Parça boyutunun etkisi (imleç, IDR sırasında):**
  - adb: 32 KB → 34.6 / 69.7, 64 KB → 41.4 / 84.5, 128 KB → 34.5 / 69.4. adb kendi soket çoklamasını tek USB borusunda FIFO yapıyor, uygulama parça boyutu belirleyici değil.
  - AOA: 32 KB → 4.1 / 80.9, 64 KB → 6.0 / 87.7, 128 KB → 10.4 / 120.6, tek yazma → 122 / 407. Tek boruda araya kontrol sokmak p50'yi çok düşürüyor, ama p99 kuyruğu kalıyor.

## AOA ile ilgili bulgular (S15 / gelecek için kalıcı bilgi)
1. **`f_accessory` mesaj semantiği:** her `read()` tek bir USB isteğini (≤ 16 KiB) tüketiyor, çağıranın buffer'ına sığmayanı **atıyor**. Önce 16 B başlık okumak her ikinci mesajı kaybettirdi.
2. **16 KiB'tan büyük okuma veya `available()` → `EINVAL`.** `FIONREAD` desteklenmiyor; `BufferedInputStream.read` bunu çağırıyor. Çözüm: her seferinde tam 16 KiB okuyan, `available()` çağırmayan sarmalayıcı (`AccessoryInputStream`).
3. **Verim ≈10 MB/s:** sürücü okuma başına tek istek kuyruklayınca boru doluyor ama boşalmıyor. adb'nin FunctionFS (AIO) yolu 2.5 kat hızlı.
4. **Yarım kalan oturum kuyrukta veri bırakıyor:** yeni oturum yanlış hizada başlıyor. Host her oturumdan önce `USBDEVFS_RESET` yapmalı (cihaz normal moda döner, el sıkışma yinelenir).
5. İzin penceresi: ilk bağlantıda ve her APK yeniden kurulumundan sonra kullanıcı onayı gerekiyor.
6. AOA'nın tek avantajı küçük mesaj gecikmesi (RTT p50 0.2 ms) ve tek borudaki önceliklendirme. Verim ve kuyruk sorunları bu avantajı geçersiz kılıyor.

## K-12 tek seçim ölçütü (aynen uygulandı)
- adb ölçütleri: 250 KB p99 ≤ 5 ms ❌ (18.7), 2 MB p99 ≤ 30 ms ❌ (105), IDR sırasında imleç p99 ≤ 3 ms ❌ (84.5). USB 2.0'da 250 KB'nin saf aktarımı bile ≈10 ms.
- AOA hepsini karşılamıyor (98 / 492 / 88 ms) ve 250 KB p99'da adb'den 80 ms **kötü**.
- **→ adb birincil.** AOA M6/S15'ten de çıkarılır, ancak USB 3 tekrarı aksini gösterirse yeniden değerlendirilir.

## Ek karar: bağlantı hızına duyarlı hız kontrolü (USB 2.0 profili)
- adb üzerinde kontrol/imleç mesajları **video baytlarıyla aynı FIFO'da** bekliyor. Bu yüzden USB 2.0'da imleç gecikmesi ≈ uçuştaki video baytı / 24.7 MB/s. Gecikme dostu tek çare kareleri küçük tutmak.
- Host, `/sys/bus/usb/devices/<tablet>/speed` değerini okur (480 = USB 2, ≥5000 = USB 3) ve RateController'a profil verir:

| Parametre | USB 3 profili (≥ 5000; USB 3 tekrarıyla doğrulanacak) | **USB 2 profili (480)** | USB 2 aktarım süresi |
|---|---|---|---|
| P-kare tavanı | `max(125 KB, 250 KB × r)` | **`max(48 KB, 96 KB × r)`** | ≤ 4 ms |
| IDR tavanı | 2 MB | **384 KB** | ≈16 ms (yalnızca oturum başı ve mod değişimi) |
| İyileştirme karesi tavanı | 1 MB | **192 KB** | ≈8 ms (ekran durağanken) |
| Ortalama hedef | `max(20, 40 × r)` Mbps | **`max(10, 20 × r)` Mbps** | link'in ≈%10'u |

- Bu tavanlarda, ekranın büyük kısmı her karede değişirse (video, tam ekran kaydırma) QP yükselir ve kalite düşer, ama gecikme ve imleç sınırlı kalır. Masaüstü kullanımında tipik P-kare ≈12 KB (G5) olduğu için etkisi yok.
- USB 2.0 algılanınca kullanıcıya bildirim gösterilir (K-20/S11, İnceleme Odağı 4).
