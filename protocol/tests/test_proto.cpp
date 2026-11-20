#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "alloc_counter.hpp"
#include "maya_proto.h"
#include "maya_proto_codec.hpp"

using namespace maya::proto;

namespace {

const uint8_t kAllTypes[] = {MAYA_MSG_HELLO,        MAYA_MSG_CONFIG,      MAYA_MSG_VIDEO_AU,
                             MAYA_MSG_CURSOR_SHAPE, MAYA_MSG_CURSOR_POS,  MAYA_MSG_PING,
                             MAYA_MSG_PONG,         MAYA_MSG_REQUEST_IDR, MAYA_MSG_STATS,
                             MAYA_MSG_BYE};

// Builds one wire message (header + payload bytes).
std::vector<uint8_t> make_msg(uint8_t type, uint32_t seq, std::size_t len, uint8_t fill = 0xAB) {
    auto h = encode_header(type, static_cast<uint32_t>(len), seq, 1000u + seq, 3u);
    std::vector<uint8_t> v(h.begin(), h.end());
    v.insert(v.end(), len, fill);
    return v;
}

} // namespace

TEST(Header, RoundTripAllTypes) {
    for (uint8_t t : kAllTypes) {
        EXPECT_TRUE(is_known_type(t));
        auto h = encode_header(t, 12345, 0xDEADBEEFu, 0x0123456789ABCDEFull, 7u);
        MsgHeaderView v{};
        ASSERT_TRUE(decode_header(std::span<const uint8_t, 24>(h), v));
        EXPECT_EQ(v.type, t);
        EXPECT_EQ(v.len, 12345u);
        EXPECT_EQ(v.seq, 0xDEADBEEFu);
        EXPECT_EQ(v.t_capture_us, 0x0123456789ABCDEFull);
        EXPECT_EQ(v.flags, 7u);
    }
    EXPECT_FALSE(is_known_type(0));
    EXPECT_FALSE(is_known_type(0x11));
    EXPECT_FALSE(is_known_type(0xFF));
}

TEST(Header, LenBounds0AndMax) {
    for (uint32_t len : {0u, MAYA_MAX_PAYLOAD}) {
        auto h = encode_header(MAYA_MSG_VIDEO_AU, len, 1, 2, 0);
        MsgHeaderView v{};
        ASSERT_TRUE(decode_header(std::span<const uint8_t, 24>(h), v));
        EXPECT_EQ(v.len, len);
        EXPECT_EQ(v.type, MAYA_MSG_VIDEO_AU);
    }
    EXPECT_EQ(pack_type_len(0x10, 0x1FFFFFFu), 0x10FFFFFFu); // len masked to 24 bits
    EXPECT_EQ(pack_type_len(0x7F, 5), 0x7F000005u);
    // Wire bytes: little-endian type_len, reserved is zero.
    auto h = encode_header(0x10, 0x010203, 0, 0, 0);
    EXPECT_EQ(h[0], 0x03);
    EXPECT_EQ(h[3], 0x10);
    EXPECT_EQ(h[20], 0);
}

TEST(Header, DecodeRejectsTypeZero) {
    auto h = encode_header(0, 10, 1, 2, 3);
    MsgHeaderView v{};
    EXPECT_FALSE(decode_header(std::span<const uint8_t, 24>(h), v));
}

TEST(Sizes, AllStructs) {
    EXPECT_EQ(sizeof(MayaMsgHeader), 24u);
    EXPECT_EQ(sizeof(MayaCodecCap), 12u);
    EXPECT_EQ(sizeof(MayaHello), 188u);
    EXPECT_EQ(sizeof(MayaConfig), 20u);
    EXPECT_EQ(sizeof(MayaCursorShape), 12u);
    EXPECT_EQ(sizeof(MayaCursorPos), 16u);
    EXPECT_EQ(sizeof(MayaPing), 8u);
    EXPECT_EQ(sizeof(MayaPong), 24u);
    EXPECT_EQ(sizeof(MayaRequestIdr), 4u);
    EXPECT_EQ(sizeof(MayaBye), 4u);
    EXPECT_EQ(sizeof(MayaFrameSample), 32u);
    EXPECT_EQ(sizeof(MayaStats), 1064u);
    EXPECT_EQ(offsetof(MayaMsgHeader, t_capture_us), 8u);
    EXPECT_EQ(offsetof(MayaMsgHeader, flags), 16u);
    EXPECT_EQ(offsetof(MayaHello, refresh_rates_x100), 12u);
    EXPECT_EQ(offsetof(MayaHello, codecs), 28u);
    EXPECT_EQ(offsetof(MayaHello, decoder_name), 124u);
    EXPECT_EQ(offsetof(MayaConfig, color_standard), 16u);
    EXPECT_EQ(offsetof(MayaCursorPos, visible), 12u);
    EXPECT_EQ(offsetof(MayaPong, t2_client_tx_us), 16u);
    EXPECT_EQ(offsetof(MayaFrameSample, t_swap_us), 24u);
    EXPECT_EQ(offsetof(MayaStats, samples), 40u);
    EXPECT_EQ(MAYA_FOURCC('h', 'v', 'c', '1'), 0x31637668u);
    EXPECT_EQ(MAYA_FOURCC_HEVC, MAYA_FOURCC('h', 'v', 'c', '1'));
    EXPECT_EQ(MAYA_PORT_VIDEO, 27183u);
    EXPECT_EQ(MAYA_PORT_CONTROL, 27184u);
    EXPECT_EQ(MAYA_MAX_PAYLOAD, 0xFFFFFFu);
}

TEST(Payload, RoundTripEachStruct) {
    std::vector<uint8_t> buf(2048, 0xEE);
    {
        MayaHello a{};
        a.proto_version = MAYA_PROTO_VERSION;
        a.panel_w = 2944;
        a.panel_h = 1840;
        a.n_refresh = 2;
        a.refresh_rates_x100[1] = 12000;
        a.n_codecs = 1;
        a.codecs[0].fourcc = MAYA_FOURCC_HEVC;
        a.codecs[0].max_w = 4096;
        std::strcpy(a.decoder_name, "c2.mtk.hevc.decoder");
        write_payload(a, buf);
        MayaHello b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(std::memcmp(&a, &b, sizeof a), 0);
        EXPECT_STREQ(b.decoder_name, "c2.mtk.hevc.decoder");
    }
    {
        MayaConfig a{};
        a.session_id = 9;
        a.codec_fourcc = MAYA_FOURCC_HEVC;
        a.enc_w = 2944;
        a.enc_h = 1840;
        a.color_standard = 1;
        a.color_range = 1;
        a.link_class = 1;
        write_payload(a, buf);
        MayaConfig b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(std::memcmp(&a, &b, sizeof a), 0);
    }
    {
        MayaCursorShape a{};
        a.shape_id = 4;
        a.w = 32;
        a.h = 32;
        a.hot_x = -3;
        a.hot_y = 5;
        write_payload(a, buf);
        MayaCursorShape b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(b.hot_x, -3);
        EXPECT_EQ(b.hot_y, 5);
        EXPECT_EQ(b.w, 32);
    }
    {
        MayaCursorPos a{};
        a.shape_id = 4;
        a.x = -100;
        a.y = 2000;
        a.visible = 1;
        write_payload(a, buf);
        MayaCursorPos b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(b.x, -100);
        EXPECT_EQ(b.y, 2000);
        EXPECT_EQ(b.visible, 1);
    }
    {
        MayaPing a{0x1122334455667788ull};
        write_payload(a, buf);
        MayaPing b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(b.t0_host_us, a.t0_host_us);
        MayaPong p{1, 2, 3};
        write_payload(p, buf);
        MayaPong q{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(p)), q));
        EXPECT_EQ(q.t0_host_us, 1u);
        EXPECT_EQ(q.t1_client_rx_us, 2u);
        EXPECT_EQ(q.t2_client_tx_us, 3u);
    }
    {
        MayaRequestIdr a{MAYA_IDR_REASON_CONFIG_CHANGE};
        write_payload(a, buf);
        MayaRequestIdr b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(b.reason, 3u);
        MayaBye c{1};
        write_payload(c, buf);
        MayaBye d{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(c)), d));
        EXPECT_EQ(d.reason, 1u);
    }
    {
        MayaStats a{};
        a.interval_ms = 1000;
        a.n_samples = 2;
        a.samples[1].seq = 77;
        a.samples[1].t_swap_us = 99;
        write_payload(a, buf.size() >= sizeof a ? std::span<uint8_t>(buf) : std::span<uint8_t>());
        MayaStats b{};
        ASSERT_TRUE(read_payload(std::span<const uint8_t>(buf).first(sizeof(a)), b));
        EXPECT_EQ(b.samples[1].seq, 77u);
        EXPECT_EQ(b.samples[1].t_swap_us, 99u);
        EXPECT_EQ(b.n_samples, 2u);
    }
    // Too-short input is rejected.
    MayaPong q{};
    EXPECT_FALSE(read_payload(std::span<const uint8_t>(buf).first(sizeof(q) - 1), q));
}

TEST(Reassembler, ByteByByte) {
    std::vector<uint8_t> scratch(4096);
    StreamReassembler r(scratch);
    auto a = make_msg(MAYA_MSG_VIDEO_AU, 1, 100, 0x11);
    auto b = make_msg(MAYA_MSG_PING, 2, 0);
    std::vector<uint8_t> all = a;
    all.insert(all.end(), b.begin(), b.end());
    int got = 0;
    for (uint8_t byte : all) {
        r.feed(std::span<const uint8_t>(&byte, 1));
        MessageView m;
        while (r.next(m)) {
            if (got == 0) {
                EXPECT_EQ(m.hdr.type, MAYA_MSG_VIDEO_AU);
                EXPECT_EQ(m.hdr.seq, 1u);
                EXPECT_EQ(m.hdr.flags, 3u);
                EXPECT_EQ(m.payload.size(), 100u);
                EXPECT_EQ(m.payload[99], 0x11);
            } else {
                EXPECT_EQ(m.hdr.type, MAYA_MSG_PING);
                EXPECT_EQ(m.payload.size(), 0u);
            }
            ++got;
        }
    }
    EXPECT_EQ(got, 2);
    EXPECT_EQ(r.error(), ProtoError::None);
    EXPECT_EQ(r.buffered(), 0u);
}

TEST(Reassembler, TwoMessagesOneFeed) {
    std::vector<uint8_t> scratch(4096);
    StreamReassembler r(scratch);
    auto a = make_msg(MAYA_MSG_VIDEO_AU, 5, 10);
    auto b = make_msg(MAYA_MSG_VIDEO_AU, 6, 20);
    a.insert(a.end(), b.begin(), b.end());
    r.feed(a);
    MessageView m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.seq, 5u);
    EXPECT_EQ(m.payload.size(), 10u);
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.seq, 6u);
    EXPECT_EQ(m.payload.size(), 20u);
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::None);
}

TEST(Reassembler, SkipsUnknownTypes) {
    std::vector<uint8_t> scratch(4096);
    StreamReassembler r(scratch);
    std::vector<uint8_t> all;
    for (uint32_t i = 0; i < 3; ++i) {
        auto u = make_msg(0x55, i, 30 + i);
        all.insert(all.end(), u.begin(), u.end());
    }
    auto k = make_msg(MAYA_MSG_PONG, 9, 24);
    all.insert(all.end(), k.begin(), k.end());
    // Feed in two pieces, splitting inside an unknown payload.
    r.feed(std::span<const uint8_t>(all).first(50));
    MessageView m;
    EXPECT_FALSE(r.next(m));
    r.feed(std::span<const uint8_t>(all).subspan(50));
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.type, MAYA_MSG_PONG);
    EXPECT_EQ(m.hdr.seq, 9u);
    EXPECT_EQ(r.skipped_unknown(), 3u);
    EXPECT_EQ(r.error(), ProtoError::None);
}

TEST(Reassembler, PayloadTooLarge) {
    std::vector<uint8_t> scratch(4096);
    StreamReassembler r(scratch, 100);
    auto h = encode_header(MAYA_MSG_VIDEO_AU, 101, 1, 0, 0);
    r.feed(h);
    MessageView m;
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::PayloadTooLarge);
    // Sticky: even a valid message afterwards is not delivered.
    auto ok = make_msg(MAYA_MSG_PING, 2, 8);
    r.feed(ok);
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::PayloadTooLarge);
}

TEST(Reassembler, BadHeaderTypeZero) {
    std::vector<uint8_t> scratch(256);
    StreamReassembler r(scratch);
    auto h = encode_header(0, 4, 1, 0, 0);
    r.feed(h);
    MessageView m;
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::BadHeader);
}

TEST(Reassembler, ScratchTooSmall) {
    std::vector<uint8_t> scratch(1024);
    StreamReassembler r(scratch);
    auto h = encode_header(MAYA_MSG_VIDEO_AU, 2 * 1024 * 1024, 1, 0, 0);
    r.feed(h);
    MessageView m;
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::ScratchTooSmall);
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::ScratchTooSmall);

    // feed() that can never fit also reports ScratchTooSmall without overflow.
    std::vector<uint8_t> tiny(16);
    StreamReassembler r2(tiny);
    std::vector<uint8_t> big(64, 1);
    r2.feed(big);
    EXPECT_EQ(r2.error(), ProtoError::ScratchTooSmall);
    EXPECT_FALSE(r2.next(m));
}

TEST(Reassembler, PartialThenEof) {
    std::vector<uint8_t> scratch(4096);
    {
        StreamReassembler r(scratch);
        auto a = make_msg(MAYA_MSG_VIDEO_AU, 1, 50);
        r.feed(std::span<const uint8_t>(a).first(10)); // partial header
        MessageView m;
        EXPECT_FALSE(r.next(m));
        EXPECT_EQ(r.error(), ProtoError::None);
        EXPECT_EQ(r.buffered(), 10u);
    }
    {
        StreamReassembler r(scratch);
        auto a = make_msg(MAYA_MSG_VIDEO_AU, 1, 50);
        r.feed(std::span<const uint8_t>(a).first(40)); // header + partial payload
        MessageView m;
        EXPECT_FALSE(r.next(m));
        EXPECT_EQ(r.error(), ProtoError::None);
        EXPECT_EQ(r.buffered(), 40u);
    }
}

TEST(Reassembler, ZeroCopyWriteAreaCommit) {
    std::vector<uint8_t> scratch(256);
    StreamReassembler r(scratch);
    // Push many messages through a small scratch to force compaction.
    uint32_t seen = 0;
    for (uint32_t i = 0; i < 200; ++i) {
        auto msg = make_msg(MAYA_MSG_VIDEO_AU, i, 40 + (i % 7), static_cast<uint8_t>(i));
        std::size_t off = 0;
        while (off < msg.size()) {
            auto area = r.write_area();
            ASSERT_FALSE(area.empty());
            std::size_t n = std::min(area.size(), msg.size() - off);
            std::memcpy(area.data(), msg.data() + off, n);
            r.commit(n);
            off += n;
            MessageView m;
            while (r.next(m)) {
                EXPECT_EQ(m.hdr.seq, seen);
                EXPECT_EQ(m.payload.size(), 40u + (seen % 7));
                EXPECT_EQ(m.payload[0], static_cast<uint8_t>(seen));
                ++seen;
            }
        }
    }
    EXPECT_EQ(seen, 200u);
    EXPECT_EQ(r.error(), ProtoError::None);
}

TEST(Reassembler, CommitAfterErrorIsNoop) {
    std::vector<uint8_t> scratch(256);
    StreamReassembler r(scratch);
    auto bad = encode_header(0, 0, 0, 0, 0); // type 0 -> BadHeader
    r.feed(bad);
    MessageView m;
    EXPECT_FALSE(r.next(m));
    ASSERT_EQ(r.error(), ProtoError::BadHeader);
    std::size_t before = r.buffered();
    r.commit(100);
    EXPECT_EQ(r.buffered(), before);
}

TEST(Reassembler, SkipsOversizeUnknownType) {
    std::vector<uint8_t> big = make_msg(0x55, 1, 10000);
    std::vector<uint8_t> ping = make_msg(MAYA_MSG_PING, 2, 8);
    std::vector<uint8_t> all = big;
    all.insert(all.end(), ping.begin(), ping.end());
    for (int mode = 0; mode < 2; ++mode) {
        for (std::size_t chunk : {1u, 7u, 100u, 200u, 255u, 1000u}) {
            if (mode == 0 && chunk > 200)
                continue; // feed() must fit the scratch next to a <24 B partial header
            std::vector<uint8_t> scratch(256);
            StreamReassembler r(scratch);
            MessageView m;
            bool got = false;
            std::size_t pos = 0;
            while (pos < all.size()) {
                std::size_t n = std::min(chunk, all.size() - pos);
                if (mode == 0) {
                    r.feed(std::span<const uint8_t>(all).subspan(pos, n));
                } else {
                    auto area = r.write_area();
                    n = std::min(n, area.size());
                    ASSERT_GT(n, 0u);
                    std::memcpy(area.data(), all.data() + pos, n);
                    r.commit(n);
                }
                pos += n;
                while (r.next(m)) {
                    EXPECT_EQ(m.hdr.type, MAYA_MSG_PING);
                    got = true;
                }
                ASSERT_EQ(r.error(), ProtoError::None) << "mode " << mode << " chunk " << chunk;
            }
            EXPECT_TRUE(got) << "mode " << mode << " chunk " << chunk;
            EXPECT_EQ(r.skipped_unknown(), 1u);
            EXPECT_EQ(r.buffered(), 0u);
        }
    }
}

TEST(Reassembler, OversizeKnownTypeStillFatalAndTooLargeSticky) {
    std::vector<uint8_t> scratch(256);
    StreamReassembler r(scratch, 5000);
    auto big = make_msg(MAYA_MSG_VIDEO_AU, 1, 1000);
    r.feed(std::span<const uint8_t>(big).first(100));
    MessageView m;
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.error(), ProtoError::ScratchTooSmall);
    StreamReassembler r2(scratch, 5000);
    auto huge = make_msg(0x55, 1, 6000);
    r2.feed(std::span<const uint8_t>(huge).first(100));
    EXPECT_FALSE(r2.next(m));
    EXPECT_EQ(r2.error(), ProtoError::PayloadTooLarge);
}

TEST(Reassembler, NoAllocationsOnHotPath) {
    std::vector<uint8_t> scratch(8192);
    std::vector<uint8_t> msg = make_msg(MAYA_MSG_VIDEO_AU, 1, 64);
    std::vector<uint8_t> unk = make_msg(0x55, 3, 40);
    std::vector<uint8_t> ping = make_msg(MAYA_MSG_PING, 4, 8);
    std::vector<uint8_t> stream;
    for (const auto &v : {ping, msg, ping})
        stream.insert(stream.end(), v.begin(), v.end());
    std::vector<uint8_t> small_scratch(256);
    std::vector<uint8_t> big_unk = make_msg(0x55, 5, 1000);
    StreamReassembler r(scratch);
    StreamReassembler r2(small_scratch);
    volatile uint32_t sink = 0;

    std::size_t before = maya_test_alloc_count();
    for (int i = 0; i < 1000; ++i) {
        auto h = encode_header(MAYA_MSG_PING, 8, static_cast<uint32_t>(i), 5, 0);
        MsgHeaderView v{};
        if (decode_header(std::span<const uint8_t, 24>(h), v))
            sink = sink + v.seq;
        r.feed(msg);
        MessageView m;
        while (r.next(m))
            sink = sink + static_cast<uint32_t>(m.payload.size());
    }
    // write_area/commit with partial tails (forces compaction), unknown type, split feeds.
    for (int i = 0; i < 200; ++i) {
        std::size_t pos = 0;
        while (pos < stream.size()) {
            auto area = r.write_area();
            ASSERT_FALSE(area.empty());
            std::size_t n = std::min<std::size_t>({stream.size() - pos, area.size(), 37});
            std::memcpy(area.data(), stream.data() + pos, n);
            r.commit(n);
            pos += n;
            MessageView m;
            while (r.next(m))
                sink = sink + m.hdr.seq;
        }
        r.feed(std::span<const uint8_t>(unk).first(30));
        r.feed(std::span<const uint8_t>(unk).subspan(30));
        r.feed(std::span<const uint8_t>(msg).first(10));
        MessageView m;
        while (r.next(m))
            sink = sink + 1;
        r.feed(std::span<const uint8_t>(msg).subspan(10));
        while (r.next(m))
            sink = sink + 1;
        // Oversize unknown message through both paths.
        for (std::size_t p1 = 0; p1 < big_unk.size(); p1 += 200) {
            r2.feed(std::span<const uint8_t>(big_unk).subspan(
                p1, std::min<std::size_t>(200, big_unk.size() - p1)));
            while (r2.next(m))
                sink = sink + 1;
        }
        std::size_t p2 = 0;
        while (p2 < big_unk.size()) {
            auto area = r2.write_area();
            ASSERT_FALSE(area.empty());
            std::size_t n = std::min<std::size_t>({big_unk.size() - p2, area.size(), 91});
            std::memcpy(area.data(), big_unk.data() + p2, n);
            r2.commit(n);
            p2 += n;
            while (r2.next(m))
                sink = sink + 1;
        }
    }
    std::size_t after = maya_test_alloc_count();
    EXPECT_EQ(after - before, 0u);
    EXPECT_EQ(r.error(), ProtoError::None);
    EXPECT_EQ(r2.error(), ProtoError::None);
}
