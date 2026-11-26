#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "bitio.hpp"

namespace maya {
namespace {

std::string bits_of(const BitWriter &w, std::span<const uint8_t> buf) {
    std::string s;
    for (std::size_t i = 0; i < w.bit_size(); ++i)
        s += ((buf[i / 8] >> (7 - i % 8)) & 1) ? '1' : '0';
    return s;
}

std::string ue_bits(uint32_t v) {
    std::array<uint8_t, 16> buf{};
    BitWriter w(buf);
    w.ue(v);
    return bits_of(w, buf);
}

using Bytes = std::vector<uint8_t>;

Bytes epb(const Bytes &in) {
    Bytes out(in.size() * 2 + 4);
    std::size_t n = add_epb(in, out);
    EXPECT_NE(n, kEpbOverflow);
    out.resize(n);
    return out;
}

TEST(Bitio, UeKnownCodes) {
    EXPECT_EQ(ue_bits(0), "1");
    EXPECT_EQ(ue_bits(1), "010");
    EXPECT_EQ(ue_bits(2), "011");
    EXPECT_EQ(ue_bits(3), "00100");
    EXPECT_EQ(ue_bits(4), "00101");
    for (uint32_t v : {2943u, 1839u, 0xFFFFFFFFu}) {
        std::array<uint8_t, 16> buf{};
        BitWriter w(buf);
        w.ue(v);
        ASSERT_FALSE(w.overflowed());
        BitReader r(std::span<const uint8_t>(buf.data(), buf.size()));
        auto got = r.ue();
        ASSERT_TRUE(got.ok());
        EXPECT_EQ(got.value(), v);
    }
}

TEST(Bitio, SeMapping) {
    auto se_bits = [](int32_t v) {
        std::array<uint8_t, 16> buf{};
        BitWriter w(buf);
        w.se(v);
        return bits_of(w, buf);
    };
    EXPECT_EQ(se_bits(0), "1");
    EXPECT_EQ(se_bits(1), ue_bits(1));
    EXPECT_EQ(se_bits(-1), ue_bits(2));
    EXPECT_EQ(se_bits(-2), ue_bits(4));
    for (int32_t v : {INT32_MAX, INT32_MIN}) {
        std::array<uint8_t, 16> buf{};
        BitWriter w(buf);
        w.se(v);
        BitReader r(std::span<const uint8_t>(buf.data(), buf.size()));
        auto got = r.se();
        ASSERT_TRUE(got.ok());
        EXPECT_EQ(got.value(), v);
    }
}

TEST(Bitio, RoundTripRandom) {
    std::mt19937 rng(12345);
    auto rnd = [&](uint32_t m) {
        return m ? static_cast<uint32_t>(rng() % m) : static_cast<uint32_t>(rng());
    };
    enum Kind { U, UE, SE };
    struct Item {
        Kind k;
        unsigned n;
        int64_t v;
    };
    std::vector<Item> items;
    std::vector<uint8_t> buf(1 << 16);
    BitWriter w(buf);
    for (int i = 0; i < 1000; ++i) {
        Item it{};
        it.k = static_cast<Kind>(rnd(3));
        if (it.k == U) {
            it.n = rnd(33);
            uint64_t mask = it.n == 32 ? 0xFFFFFFFFull : ((1ull << it.n) - 1);
            it.v = static_cast<int64_t>(rnd(0) & mask);
            w.u(it.n, static_cast<uint32_t>(it.v));
        } else if (it.k == UE) {
            it.v = rnd(0) >> rnd(32);
            w.ue(static_cast<uint32_t>(it.v));
        } else {
            it.v = static_cast<int32_t>(rnd(0)) >> rnd(32);
            w.se(static_cast<int32_t>(it.v));
        }
        items.push_back(it);
    }
    ASSERT_FALSE(w.overflowed());
    BitReader r(std::span<const uint8_t>(buf.data(), (w.bit_size() + 7) / 8));
    for (const Item &it : items) {
        if (it.k == U) {
            auto g = r.u(it.n);
            ASSERT_TRUE(g.ok());
            EXPECT_EQ(g.value(), static_cast<uint32_t>(it.v));
        } else if (it.k == UE) {
            auto g = r.ue();
            ASSERT_TRUE(g.ok());
            EXPECT_EQ(g.value(), static_cast<uint32_t>(it.v));
        } else {
            auto g = r.se();
            ASSERT_TRUE(g.ok());
            EXPECT_EQ(g.value(), static_cast<int32_t>(it.v));
        }
    }
}

TEST(Bitio, TrailingBitsAlign) {
    std::array<uint8_t, 4> buf{};
    BitWriter w(buf);
    w.u(3, 0b101);
    EXPECT_FALSE(w.byte_aligned());
    w.rbsp_trailing_bits();
    EXPECT_TRUE(w.byte_aligned());
    ASSERT_EQ(w.bytes().size(), 1u);
    EXPECT_EQ(w.bytes()[0], 0b10110000);

    std::array<uint8_t, 4> buf2{};
    BitWriter w2(buf2);
    w2.u(8, 0xAB);
    w2.rbsp_trailing_bits();
    ASSERT_EQ(w2.bytes().size(), 2u);
    EXPECT_EQ(w2.bytes()[1], 0x80);
}

TEST(Bitio, ReaderErrors) {
    const std::array<uint8_t, 2> two{0xFF, 0xFF};
    BitReader r(two);
    EXPECT_FALSE(r.u(17).ok());
    BitReader r2(two);
    EXPECT_FALSE(r2.u(33).ok());
    const std::array<uint8_t, 8> zeros{};
    BitReader r3(zeros);
    EXPECT_FALSE(r3.ue().ok());
    std::array<uint8_t, 8> z33{};
    z33[4] = 0x40; // 33 leading zeros then a one
    BitReader r4(z33);
    EXPECT_FALSE(r4.ue().ok());
}

TEST(Bitio, WriterOverflowSticky) {
    std::array<uint8_t, 1> buf{};
    BitWriter w(buf);
    w.u(8, 0xA5);
    EXPECT_FALSE(w.overflowed());
    w.u(1, 1);
    EXPECT_TRUE(w.overflowed());
    EXPECT_EQ(buf[0], 0xA5);
    w.u(1, 0);
    EXPECT_TRUE(w.overflowed());
    EXPECT_EQ(buf[0], 0xA5);
    EXPECT_EQ(w.bytes().size(), 1u);
}

TEST(Bitio, EpbInsertion) {
    EXPECT_EQ(epb({0, 0, 0}), (Bytes{0, 0, 3, 0}));
    EXPECT_EQ(epb({0, 0, 1}), (Bytes{0, 0, 3, 1}));
    EXPECT_EQ(epb({0, 0, 2}), (Bytes{0, 0, 3, 2}));
    EXPECT_EQ(epb({0, 0, 3}), (Bytes{0, 0, 3, 3}));
    EXPECT_EQ(epb({0, 0, 4}), (Bytes{0, 0, 4}));
    EXPECT_EQ(epb({0, 0, 0, 0, 0}), (Bytes{0, 0, 3, 0, 0, 3, 0}));
    EXPECT_EQ(epb({0, 1, 0, 0, 5}), (Bytes{0, 1, 0, 0, 5}));
    // RBSP ending in 0x00 0x00 gets a final 0x03 (H.265 7.4.2).
    EXPECT_EQ(epb({0xAA, 0, 0}), (Bytes{0xAA, 0, 0, 3}));
}

TEST(Bitio, EpbOverflow) {
    const Bytes in{0, 0, 0};
    std::array<uint8_t, 3> small{};
    EXPECT_EQ(add_epb(in, small), kEpbOverflow);
    const Bytes nal{0, 0, 3, 0};
    std::array<uint8_t, 2> small2{};
    EXPECT_EQ(remove_epb(nal, small2), kEpbOverflow);
}

TEST(Bitio, EpbRoundTripRandom) {
    std::mt19937 rng(777);
    auto rnd = [&](uint32_t m) { return static_cast<uint32_t>(rng() % m); };
    for (int i = 0; i < 10000; ++i) {
        Bytes x(rnd(40));
        for (auto &b : x) {
            unsigned r = rnd(10);
            b = r < 6 ? 0 : static_cast<uint8_t>(r < 9 ? rnd(5) : rnd(256));
        }
        Bytes e = epb(x);
        Bytes back(e.size());
        std::size_t n = remove_epb(e, back);
        ASSERT_NE(n, kEpbOverflow);
        back.resize(n);
        ASSERT_EQ(back, x);
    }
}

} // namespace
} // namespace maya
