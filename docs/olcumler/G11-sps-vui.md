# G11 — SPS / VUI Kontrolü (packed header)

- **Tarih:** 2026-11-19
- **Oturum:** S02
- **Sonuç:** ✅ **GEÇTİ, packed header yolu.** Uygulamanın packed SPS'indeki DPB ve VUI alanları Mesa tarafından **ayrıştırılıp aynen yeniden yazılıyor**. Host tarafı SPS NAL değiştirme yedeği gerekmiyor.
- **Önemli koşul:** Packed **slice header** da gönderilmeli. Aksi halde Mesa hiçbir parametre setini yazmıyor.

## Bulgular
1. **Mesa VCN parametre setlerini kendisi üretmiyor.** `vaenc` packed'siz çıktısında yalnızca IDR (NAL 19) ve TRAIL_R (NAL 1) var. VPS/SPS/PPS yok, çözülemiyor ("PPS id out of range").
2. **Kök neden (Mesa 25.2.8 kaynağı):**
   - `src/gallium/drivers/radeonsi/radeon_vcn_enc.c`, `radeon_vcn_enc_encode_headers()`:
     ```c
     if (!num_headers || !num_slices || num_headers == num_slices) return NULL;
     ```
     Header'lar yalnızca `raw_headers` listesinde en az bir slice girdisi **ve** en az bir slice dışı girdi varsa yazılıyor. `vaenc` yalnızca VPS/SPS/PPS gönderdiği için (slice yok) hiçbir şey yazılmadı.
   - `src/gallium/frontends/va/picture_hevc_enc.c`, `vlVaHandleVAEncPackedHeaderDataBufferTypeHEVC()`: packed NAL'ları ayrıştırır (`parseEncVpsParamsH265`, `parseEncSpsParamsH265`, `parseEncPpsParamsH265`, `parseEncSliceParamsH265`) ve `raw_headers`'a ekler.
   - `radeon_vcn_enc_1_2.c`, `radeon_enc_write_sps_hevc()`: SPS'i **ayrıştırılan alanlardan yeniden yazar**:
     - `sps_max_dec_pic_buffering_minus1`, `sps_max_num_reorder_pics`, `sps_max_latency_increase_plus1` (satır 326–328)
     - `video_full_range_flag`, `colour_primaries`… (386–389)
     - conformance window
3. **Kanıt (FFmpeg 6.1 `hevc_vaapi`):** FFmpeg SEQUENCE + SLICE + MISC packed header gönderiyor. Çıktıda (trace_headers, `spikes/S02-vaenc/logs/g4-trace.txt`):
   - `sps_max_dec_pic_buffering_minus1[0]=1`, `sps_max_num_reorder_pics[0]=0`, `sps_max_latency_increase_plus1[0]=0` → hedef değerler ✅
   - Renk seçenekleriyle: `video_signal_type_present_flag=1`, `video_full_range_flag=0`, `colour_primaries=transfer=matrix=1` ✅
4. **Hizalama ve kırpma:**
   - FFmpeg 2208×1380'de kodlanan boyutu **2240×1392** yapıyor (genişlik 64'e, yükseklik 16'ya hizalı). Bu, VCN yüzey ve CTB hizalama gereği.
   - Yazdığı conformance window **hatalı:** çıktı 2240×1388 (genişlik kırpılmamış, yükseklikten 4 satır). Sentetik girişte de aynı. libx265 doğru (2208×1380).
   - Native 2944×1840 (46·64, 115·16) hizalı, sorun yok.
   - **Ürün kuralı:** `coded = align(w,64) × align(h,16)`. Conformance window host'un packed SPS'inde doğru yazılır (sağ = (coded_w−w)/2, alt = (coded_h−h)/2, 4:2:0 chroma birimi). Mesa bunu ayrıştırıp kullanıyor (`picture_hevc_enc.c:848–854`).
   - S07'de 4 modda `ffprobe` ile doğrulanmalı.

## Karar etkisi (K-10)
- SPS yolu: **packed headers.** Host; VPS, SPS, PPS ve **her kare için slice header**'ı kendi bitwriter'ıyla üretir ve gönderir (FFmpeg `vaapi_encode_h265` ile aynı model).
- Kare başı QP, packed slice header'daki `slice_qp_delta` ile VA slice parametresinde tutarlı verilir (G12).
- `SpsRewriter` (çıktı SPS'ini değiştirme) yerine `HevcHeaderWriter` (VPS/SPS/PPS/slice header üretimi) kullanılır. SPS ayrıştırıcısı testlerde doğrulayıcı olarak kalır.
