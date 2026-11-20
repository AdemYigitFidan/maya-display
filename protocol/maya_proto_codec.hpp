// maya-proto v1 codec: header encode/decode, payload copy helpers and a stream reassembler.
// Header-only, no exceptions, no allocations.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

#include "maya_proto.h"

namespace maya::proto {

static_assert(std::endian::native == std::endian::little,
              "maya-proto wire format is little-endian; byte swapping is not implemented");

struct MsgHeaderView {
    uint8_t type;
    uint32_t len;
    uint32_t seq;
    uint64_t t_capture_us;
    uint32_t flags;
};

struct MessageView {
    MsgHeaderView hdr;
    std::span<const uint8_t> payload;
};

enum class ProtoError : uint8_t { None, PayloadTooLarge, ScratchTooSmall, BadHeader };

constexpr bool is_known_type(uint8_t t) noexcept {
    switch (t) {
    case MAYA_MSG_HELLO:
    case MAYA_MSG_CONFIG:
    case MAYA_MSG_VIDEO_AU:
    case MAYA_MSG_CURSOR_SHAPE:
    case MAYA_MSG_CURSOR_POS:
    case MAYA_MSG_PING:
    case MAYA_MSG_PONG:
    case MAYA_MSG_REQUEST_IDR:
    case MAYA_MSG_STATS:
    case MAYA_MSG_BYE:
        return true;
    default:
        return false;
    }
}

constexpr uint32_t pack_type_len(uint8_t type, uint32_t len) noexcept {
    return (static_cast<uint32_t>(type) << 24) | (len & MAYA_MAX_PAYLOAD);
}

inline std::array<uint8_t, 24> encode_header(uint8_t type, uint32_t len, uint32_t seq,
                                             uint64_t t_us, uint32_t flags) noexcept {
    MayaMsgHeader h{};
    h.type_len = pack_type_len(type, len);
    h.seq = seq;
    h.t_capture_us = t_us;
    h.flags = flags;
    h.reserved = 0;
    std::array<uint8_t, 24> out;
    std::memcpy(out.data(), &h, sizeof h);
    return out;
}

// Returns false if the type byte is 0 (invalid). Unknown non-zero types decode fine.
inline bool decode_header(std::span<const uint8_t, 24> in, MsgHeaderView &out) noexcept {
    MayaMsgHeader h;
    std::memcpy(&h, in.data(), sizeof h);
    out.type = static_cast<uint8_t>(h.type_len >> 24);
    out.len = h.type_len & MAYA_MAX_PAYLOAD;
    out.seq = h.seq;
    out.t_capture_us = h.t_capture_us;
    out.flags = h.flags;
    return out.type != 0;
}

// Precondition: out.size() >= sizeof(T). If violated nothing is written.
template <class T> void write_payload(const T &v, std::span<uint8_t> out) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (out.size() < sizeof(T))
        return;
    std::memcpy(out.data(), &v, sizeof(T));
}

template <class T> bool read_payload(std::span<const uint8_t> in, T &v) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (in.size() < sizeof(T))
        return false;
    std::memcpy(&v, in.data(), sizeof(T));
    return true;
}

// Reassembles messages from a byte stream into a caller-provided linear scratch buffer.
// Data lives in scratch[rd_, wr_). Compaction (memmove) is lazy.
//
// Usage contract: after every feed()/commit() the caller MUST drain next() until it returns false
// before feeding more, otherwise the scratch can fill up. A feed() that does not fit is a sticky
// ScratchTooSmall error (nothing is partially copied). Oversize messages of an UNKNOWN type
// (24 + len > scratch size, len <= max_payload) are skipped without buffering their payload;
// oversize messages of a known type are ScratchTooSmall; len > max_payload is PayloadTooLarge.
class StreamReassembler {
  public:
    explicit StreamReassembler(std::span<uint8_t> scratch,
                               uint32_t max_payload = MAYA_MAX_PAYLOAD) noexcept
        : buf_(scratch), max_payload_(max_payload) {}

    // Copies bytes into the scratch. Sets ScratchTooSmall if they cannot fit.
    void feed(std::span<const uint8_t> bytes) noexcept {
        if (error_ != ProtoError::None)
            return;
        if (discard_ != 0) {
            std::size_t d = bytes.size() < discard_ ? bytes.size() : discard_;
            discard_ -= d;
            bytes = bytes.subspan(d);
        }
        if (bytes.empty())
            return;
        if (bytes.size() > buf_.size() - wr_)
            compact();
        if (bytes.size() > buf_.size() - wr_) {
            error_ = ProtoError::ScratchTooSmall;
            return;
        }
        std::memcpy(buf_.data() + wr_, bytes.data(), bytes.size());
        wr_ += bytes.size();
    }

    // Free tail of the scratch for a zero-copy recv(). Empty once an error is set.
    std::span<uint8_t> write_area() noexcept {
        if (error_ != ProtoError::None)
            return {};
        compact();
        return buf_.subspan(wr_);
    }

    // Marks n bytes of the last write_area() as received.
    void commit(std::size_t n) noexcept {
        if (error_ != ProtoError::None)
            return;
        std::size_t room = buf_.size() - wr_;
        n = n < room ? n : room;
        if (discard_ != 0) {
            // The buffer is empty while discarding: drop the head of the new bytes and move the
            // rest (the start of the next message) to the front.
            std::size_t d = n < discard_ ? n : discard_;
            discard_ -= d;
            std::size_t rest = n - d;
            if (rest != 0)
                std::memmove(buf_.data(), buf_.data() + wr_ + d, rest);
            rd_ = 0;
            wr_ = rest;
            return;
        }
        wr_ += n;
    }

    // Payload span points into scratch; valid until the next feed/commit/next/write_area.
    bool next(MessageView &out) noexcept {
        for (;;) {
            if (error_ != ProtoError::None)
                return false;
            std::size_t avail = wr_ - rd_;
            if (avail < MAYA_HEADER_SIZE)
                return false;
            MsgHeaderView h;
            if (!decode_header(std::span<const uint8_t, 24>(buf_.data() + rd_, 24), h)) {
                error_ = ProtoError::BadHeader;
                return false;
            }
            if (h.len > max_payload_) {
                error_ = ProtoError::PayloadTooLarge;
                return false;
            }
            std::size_t total = MAYA_HEADER_SIZE + static_cast<std::size_t>(h.len);
            if (total > buf_.size()) {
                if (is_known_type(h.type)) {
                    error_ = ProtoError::ScratchTooSmall;
                    return false;
                }
                // Oversize unknown type: drop header, then discard the payload as it arrives.
                ++skipped_unknown_;
                std::size_t have = avail - MAYA_HEADER_SIZE;
                std::size_t d = have < h.len ? have : static_cast<std::size_t>(h.len);
                discard_ = static_cast<std::size_t>(h.len) - d;
                rd_ += MAYA_HEADER_SIZE + d;
                if (rd_ == wr_)
                    rd_ = wr_ = 0;
                continue;
            }
            if (avail < total)
                return false;
            const uint8_t *payload = buf_.data() + rd_ + MAYA_HEADER_SIZE;
            rd_ += total;
            if (!is_known_type(h.type)) {
                ++skipped_unknown_;
                continue;
            }
            out.hdr = h;
            out.payload = std::span<const uint8_t>(payload, h.len);
            return true;
        }
    }

    ProtoError error() const noexcept { return error_; }
    uint64_t skipped_unknown() const noexcept { return skipped_unknown_; }
    std::size_t buffered() const noexcept { return wr_ - rd_; }

  private:
    void compact() noexcept {
        if (rd_ == 0)
            return;
        std::size_t n = wr_ - rd_;
        if (n != 0)
            std::memmove(buf_.data(), buf_.data() + rd_, n);
        rd_ = 0;
        wr_ = n;
    }

    std::span<uint8_t> buf_;
    uint32_t max_payload_;
    std::size_t rd_ = 0;
    std::size_t wr_ = 0;
    ProtoError error_ = ProtoError::None;
    uint64_t skipped_unknown_ = 0;
    std::size_t discard_ = 0; // payload bytes of an oversize unknown message still to drop
};

} // namespace maya::proto
