#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

#include "result.hpp"

namespace maya {

// MSB-first bit writer over a caller-owned fixed buffer. No heap. Overflow is sticky:
// a write that does not fit is dropped entirely and sets overflowed().
class BitWriter {
  public:
    explicit BitWriter(std::span<uint8_t> buf) : buf_(buf) {}

    void u(unsigned nbits, uint32_t v); // 0..32 bits
    void ue(uint32_t v);
    void se(int32_t v);
    void rbsp_trailing_bits(); // 1 then zeros up to the byte boundary

    bool byte_aligned() const { return bits_ % 8 == 0; }
    bool overflowed() const { return overflow_; }
    std::size_t bit_size() const { return bits_; }
    std::span<const uint8_t> bytes() const { return {buf_.data(), bits_ / 8}; } // whole bytes only

  private:
    void put(unsigned nbits, uint64_t v); // nbits <= 64
    void ue64(uint64_t v);

    std::span<uint8_t> buf_;
    std::size_t bits_ = 0;
    bool overflow_ = false;
};

class BitReader {
  public:
    explicit BitReader(std::span<const uint8_t> buf) : buf_(buf) {}

    Result<uint32_t> u(unsigned nbits); // 0..32 bits
    Result<uint32_t> ue();
    Result<int32_t> se();
    std::size_t bits_left() const { return buf_.size() * 8 - pos_; }

  private:
    Result<uint64_t> ue64();
    unsigned bit_at(std::size_t pos) const {
        return (static_cast<unsigned>(buf_[pos / 8]) >> (7 - pos % 8)) & 1u;
    }

    std::span<const uint8_t> buf_;
    std::size_t pos_ = 0;
};

inline constexpr std::size_t kEpbOverflow = SIZE_MAX;

// rbsp -> NAL payload with emulation_prevention_three_byte inserted. Returns bytes written.
std::size_t add_epb(std::span<const uint8_t> rbsp, std::span<uint8_t> out);
// Inverse of add_epb.
std::size_t remove_epb(std::span<const uint8_t> nal, std::span<uint8_t> out);

} // namespace maya
