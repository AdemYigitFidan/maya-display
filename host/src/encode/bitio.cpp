#include "bitio.hpp"

namespace maya {

void BitWriter::put(unsigned nbits, uint64_t v) {
    if (overflow_)
        return;
    if (bits_ + nbits > buf_.size() * 8) {
        overflow_ = true;
        return;
    }
    for (unsigned i = nbits; i-- > 0;) {
        const std::size_t byte = bits_ / 8;
        const unsigned shift = 7 - static_cast<unsigned>(bits_ % 8);
        if (shift == 7)
            buf_[byte] = 0;
        buf_[byte] = static_cast<uint8_t>(buf_[byte] | (((v >> i) & 1u) << shift));
        ++bits_;
    }
}

void BitWriter::u(unsigned nbits, uint32_t v) {
    if (nbits > 32) {
        overflow_ = true;
        return;
    }
    put(nbits, v);
}

void BitWriter::ue64(uint64_t v) {
    const uint64_t x = v + 1;
    const unsigned len = static_cast<unsigned>(std::bit_width(x)) - 1;
    put(len, 0);
    put(len + 1, x);
}

void BitWriter::ue(uint32_t v) { ue64(v); }

void BitWriter::se(int32_t v) {
    const int64_t k = v;
    ue64(k > 0 ? static_cast<uint64_t>(2 * k - 1) : static_cast<uint64_t>(-2 * k));
}

void BitWriter::rbsp_trailing_bits() {
    put(1, 1);
    put(static_cast<unsigned>((8 - bits_ % 8) % 8), 0);
}

Result<uint32_t> BitReader::u(unsigned nbits) {
    if (nbits > 32)
        return Err(1, "BitReader::u: nbits > 32");
    if (nbits > bits_left())
        return Err(2, "BitReader::u: out of data");
    uint64_t v = 0;
    for (unsigned i = 0; i < nbits; ++i, ++pos_)
        v = (v << 1) | bit_at(pos_);
    return static_cast<uint32_t>(v);
}

Result<uint64_t> BitReader::ue64() {
    unsigned zeros = 0;
    for (;;) {
        if (bits_left() == 0)
            return Err(2, "BitReader::ue: out of data");
        const unsigned bit = bit_at(pos_);
        ++pos_;
        if (bit)
            break;
        if (++zeros > 32)
            return Err(3, "BitReader::ue: more than 32 leading zeros");
    }
    uint64_t suffix = 0;
    if (zeros > bits_left())
        return Err(2, "BitReader::ue: out of data");
    for (unsigned i = 0; i < zeros; ++i, ++pos_)
        suffix = (suffix << 1) | bit_at(pos_);
    return ((uint64_t{1} << zeros) | suffix) - 1;
}

Result<uint32_t> BitReader::ue() {
    auto r = ue64();
    if (!r.ok())
        return r.error();
    if (r.value() > UINT32_MAX)
        return Err(4, "BitReader::ue: value exceeds 32 bits");
    return static_cast<uint32_t>(r.value());
}

Result<int32_t> BitReader::se() {
    auto r = ue64();
    if (!r.ok())
        return r.error();
    const uint64_t k = r.value();
    const int64_t v = (k & 1) ? static_cast<int64_t>((k + 1) / 2) : -static_cast<int64_t>(k / 2);
    if (v > INT32_MAX || v < INT32_MIN)
        return Err(4, "BitReader::se: value exceeds 32 bits");
    return static_cast<int32_t>(v);
}

std::size_t add_epb(std::span<const uint8_t> rbsp, std::span<uint8_t> out) {
    std::size_t n = 0;
    unsigned zeros = 0;
    for (const uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            if (n >= out.size())
                return kEpbOverflow;
            out[n++] = 3;
            zeros = 0;
        }
        if (n >= out.size())
            return kEpbOverflow;
        out[n++] = b;
        zeros = b == 0 ? zeros + 1 : 0;
    }
    if (zeros >= 2) { // NAL must not end in 0x00 (H.265 7.4.2)
        if (n >= out.size())
            return kEpbOverflow;
        out[n++] = 3;
    }
    return n;
}

std::size_t remove_epb(std::span<const uint8_t> nal, std::span<uint8_t> out) {
    std::size_t n = 0;
    unsigned zeros = 0;
    for (const uint8_t b : nal) {
        if (zeros >= 2 && b == 3) {
            zeros = 0;
            continue;
        }
        if (n >= out.size())
            return kEpbOverflow;
        out[n++] = b;
        zeros = b == 0 ? zeros + 1 : 0;
    }
    return n;
}

} // namespace maya
