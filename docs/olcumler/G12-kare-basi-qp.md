# G12 — Kare Başı QP (CQP) ve VBR Yedeği

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **İçerik:** `ffplay testsrc2` video, DP-5 native.
- **Araç:** `vaenc --qp-pattern 22,30,40,30` (120 kare). Loglar `spikes/S02-vaenc/logs/g12-*`.
- **Sonuç:** ✅ **GEÇTİ.** CQP modunda QP her karede değiştirilebiliyor ve kare boyutu QP'yi birebir izliyor. Birincil RC yolu **host tarafı CQP**.

## Kare başı QP → ortalama kare boyutu (bayt)
| QP | `--qp-mode init` (`pic_init_qp=Q`) | `--qp-mode delta` (`pic_init_qp=26`, `slice_qp_delta=Q−26`) | sabit QP referansı |
|---|---|---|---|
| 22 | 82 766 | 82 238 | — |
| 30 | 33 861 | 32 886 | 34 598 (`--qp 30`) |
| 40 | 7 105 | 6 964 | — |

İki yöntem de çalışıyor. Ürün packed slice header gönderdiği için (G11) Mesa slice QP'sini slice header'dan da ayrıştırır. QP, VA slice parametresi ve packed slice header'da aynı değerle verilir.

## VBR yedeği
| Ayar | ort. kare | p95 | maks. | ort. bit hızı |
|---|---|---|---|---|
| VBR 20 Mbps, MaxFrameSize yok | 85.3 KB | 93.8 KB | 108 KB | **41 Mbps** (hedefin 2 katı) |
| VBR 20 Mbps + MaxFrameSize 60 000 B | 60.3 KB | 63.5 KB | 65 KB | 29 Mbps |

- VBR hedefi tutmadı. Spike'ta HRD/`VAEncMiscParameterHRD` verilmedi, `window_size` vb. ayarlar ince ayarsız.
- MaxFrameSize yaklaşık uygulanıyor (+%8 aşım). Yedek yol olarak kullanılabilir ama ince ayar gerektirir.
- Birincil yol CQP olduğu için VBR'nin ince ayarı yapılmadı.

## Karar etkisi
- **K-10:** RC yolu = **CQP + host RateController**. Kare başı QP, P-kare tavanı ve iyileştirme karesi tek mekanizmayla yönetilir. MaxFrameSize yalnızca VBR yedeğinde.
