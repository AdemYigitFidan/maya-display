/*
 * maya-proto v1: wire format shared by maya-hostd (C++20) and the Android NDK core.
 * Wire layout == in-memory layout. All fields little-endian and naturally aligned;
 * padding is explicit. See PROTOCOL.md.
 * C11 and C++ compatible; depends only on <stdint.h> and <stddef.h>.
 */
#ifndef MAYA_PROTO_H
#define MAYA_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define MAYA_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MAYA_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#define MAYA_PROTO_VERSION 1u
#define MAYA_PORT_VIDEO 27183u
#define MAYA_PORT_CONTROL 27184u
#define MAYA_HEADER_SIZE 24u
#define MAYA_MAX_PAYLOAD 0xFFFFFFu

/* 'a' is the lowest byte (little-endian on the wire). */
#define MAYA_FOURCC(a, b, c, d)                                                                    \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define MAYA_FOURCC_HEVC MAYA_FOURCC('h', 'v', 'c', '1')
#define MAYA_FOURCC_AV1 MAYA_FOURCC('a', 'v', '0', '1')
#define MAYA_FOURCC_AVC MAYA_FOURCC('a', 'v', 'c', '1')

/* MayaMsgHeader.flags */
#define MAYA_FLAG_KEYFRAME (1u << 0)
#define MAYA_FLAG_CODEC_CONFIG (1u << 1)
#define MAYA_FLAG_REFINEMENT (1u << 2)

/* MayaCodecCap.flags / HELLO capabilities */
#define MAYA_CAP_NATIVE60 (1u << 0)
#define MAYA_CAP_LOW_LATENCY (1u << 1)

/* MayaRequestIdr.reason */
#define MAYA_BYE_REASON_NORMAL 0u
#define MAYA_BYE_REASON_VERSION 1u
#define MAYA_BYE_REASON_INTERNAL 2u

#define MAYA_IDR_REASON_DECODER_ERROR 1
#define MAYA_IDR_REASON_START 2
#define MAYA_IDR_REASON_CONFIG_CHANGE 3

#define MAYA_MAX_CODECS 8
#define MAYA_MAX_REFRESH 8
#define MAYA_MAX_FRAME_SAMPLES 32
#define MAYA_DECODER_NAME_LEN 64

enum MayaMsgType {
    MAYA_MSG_HELLO = 0x01,
    MAYA_MSG_CONFIG = 0x02,
    MAYA_MSG_VIDEO_AU = 0x10,
    MAYA_MSG_CURSOR_SHAPE = 0x20,
    MAYA_MSG_CURSOR_POS = 0x21,
    MAYA_MSG_PING = 0x30,
    MAYA_MSG_PONG = 0x31,
    MAYA_MSG_REQUEST_IDR = 0x40,
    MAYA_MSG_STATS = 0x41,
    MAYA_MSG_BYE = 0x7F
};

/* type_len = (type << 24) | len, len <= MAYA_MAX_PAYLOAD. */
typedef struct MayaMsgHeader {
    uint32_t type_len;
    uint32_t seq;
    uint64_t t_capture_us;
    uint32_t flags;
    uint32_t reserved;
} MayaMsgHeader;

typedef struct MayaCodecCap {
    uint32_t fourcc;
    uint16_t max_w;
    uint16_t max_h;
    uint32_t flags;
} MayaCodecCap;

typedef struct MayaHello {
    uint16_t proto_version;
    uint16_t android_api;
    uint16_t panel_w;
    uint16_t panel_h;
    uint16_t panel_ppi_x10;
    uint8_t n_refresh;
    uint8_t n_codecs;
    uint16_t refresh_rates_x100[MAYA_MAX_REFRESH];
    MayaCodecCap codecs[MAYA_MAX_CODECS];
    char decoder_name[MAYA_DECODER_NAME_LEN];
} MayaHello;

typedef struct MayaConfig {
    uint32_t session_id;
    uint32_t codec_fourcc;
    uint16_t enc_w;
    uint16_t enc_h;
    uint16_t logical_w;
    uint16_t logical_h;
    uint8_t color_standard;    /* 1 = BT.709 */
    uint8_t color_range;       /* 0 limited, 1 full */
    uint8_t scale_filter_hint; /* 0 auto */
    uint8_t link_class;        /* 0 usb2, 1 usb3; informational */
} MayaConfig;

/* Followed by w*h*4 bytes ARGB8888 (not premultiplied). */
typedef struct MayaCursorShape {
    uint32_t shape_id;
    uint16_t w;
    uint16_t h;
    int16_t hot_x;
    int16_t hot_y;
} MayaCursorShape;

typedef struct MayaCursorPos {
    uint32_t shape_id;
    int32_t x;
    int32_t y;
    uint8_t visible;
    uint8_t pad[3];
} MayaCursorPos;

typedef struct MayaPing {
    uint64_t t0_host_us;
} MayaPing;

typedef struct MayaPong {
    uint64_t t0_host_us;
    uint64_t t1_client_rx_us;
    uint64_t t2_client_tx_us;
} MayaPong;

typedef struct MayaRequestIdr {
    uint32_t reason;
} MayaRequestIdr;

typedef struct MayaBye {
    uint32_t reason;
} MayaBye;

typedef struct MayaFrameSample {
    uint32_t seq;
    uint32_t pad;
    uint64_t t_recv_us;
    uint64_t t_decoded_us;
    uint64_t t_swap_us;
} MayaFrameSample;

typedef struct MayaStats {
    uint32_t interval_ms;
    uint32_t frames_recv;
    uint32_t frames_decoded;
    uint32_t frames_rendered;
    uint32_t frames_dropped;
    uint32_t decode_us_p50;
    uint32_t decode_us_p95;
    uint32_t render_us_p50;
    uint32_t render_us_p95;
    uint32_t n_samples;
    MayaFrameSample samples[MAYA_MAX_FRAME_SAMPLES];
} MayaStats;

MAYA_STATIC_ASSERT(sizeof(MayaMsgHeader) == 24, "MayaMsgHeader size");
MAYA_STATIC_ASSERT(sizeof(MayaMsgHeader) == MAYA_HEADER_SIZE, "MayaMsgHeader size");
MAYA_STATIC_ASSERT(offsetof(MayaMsgHeader, seq) == 4, "MayaMsgHeader.seq");
MAYA_STATIC_ASSERT(offsetof(MayaMsgHeader, t_capture_us) == 8, "MayaMsgHeader.t_capture_us");
MAYA_STATIC_ASSERT(offsetof(MayaMsgHeader, flags) == 16, "MayaMsgHeader.flags");
MAYA_STATIC_ASSERT(offsetof(MayaMsgHeader, reserved) == 20, "MayaMsgHeader.reserved");
MAYA_STATIC_ASSERT(sizeof(MayaCodecCap) == 12, "MayaCodecCap size");
MAYA_STATIC_ASSERT(offsetof(MayaCodecCap, flags) == 8, "MayaCodecCap.flags");
MAYA_STATIC_ASSERT(sizeof(MayaHello) == 188, "MayaHello size");
MAYA_STATIC_ASSERT(offsetof(MayaHello, n_refresh) == 10, "MayaHello.n_refresh");
MAYA_STATIC_ASSERT(offsetof(MayaHello, refresh_rates_x100) == 12, "MayaHello.refresh_rates_x100");
MAYA_STATIC_ASSERT(offsetof(MayaHello, codecs) == 28, "MayaHello.codecs");
MAYA_STATIC_ASSERT(offsetof(MayaHello, decoder_name) == 124, "MayaHello.decoder_name");
MAYA_STATIC_ASSERT(sizeof(MayaConfig) == 20, "MayaConfig size");
MAYA_STATIC_ASSERT(offsetof(MayaConfig, enc_w) == 8, "MayaConfig.enc_w");
MAYA_STATIC_ASSERT(offsetof(MayaConfig, color_standard) == 16, "MayaConfig.color_standard");
MAYA_STATIC_ASSERT(offsetof(MayaConfig, link_class) == 19, "MayaConfig.link_class");
MAYA_STATIC_ASSERT(sizeof(MayaCursorShape) == 12, "MayaCursorShape size");
MAYA_STATIC_ASSERT(offsetof(MayaCursorShape, hot_x) == 8, "MayaCursorShape.hot_x");
MAYA_STATIC_ASSERT(sizeof(MayaCursorPos) == 16, "MayaCursorPos size");
MAYA_STATIC_ASSERT(offsetof(MayaCursorPos, visible) == 12, "MayaCursorPos.visible");
MAYA_STATIC_ASSERT(sizeof(MayaPing) == 8, "MayaPing size");
MAYA_STATIC_ASSERT(sizeof(MayaPong) == 24, "MayaPong size");
MAYA_STATIC_ASSERT(offsetof(MayaPong, t2_client_tx_us) == 16, "MayaPong.t2_client_tx_us");
MAYA_STATIC_ASSERT(sizeof(MayaRequestIdr) == 4, "MayaRequestIdr size");
MAYA_STATIC_ASSERT(sizeof(MayaBye) == 4, "MayaBye size");
MAYA_STATIC_ASSERT(sizeof(MayaFrameSample) == 32, "MayaFrameSample size");
MAYA_STATIC_ASSERT(offsetof(MayaFrameSample, t_recv_us) == 8, "MayaFrameSample.t_recv_us");
MAYA_STATIC_ASSERT(sizeof(MayaStats) == 1064, "MayaStats size");
MAYA_STATIC_ASSERT(offsetof(MayaStats, n_samples) == 36, "MayaStats.n_samples");
MAYA_STATIC_ASSERT(offsetof(MayaStats, samples) == 40, "MayaStats.samples");

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MAYA_PROTO_H */
