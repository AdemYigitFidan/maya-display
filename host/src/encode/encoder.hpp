#pragma once
#include <va/va.h>

#include <cstdint>
#include <span>

#include "frame_pacer.hpp"
#include "result.hpp"

namespace maya {

enum class RcMode { Cqp };

struct EncoderConfig {
    uint32_t width = 0, height = 0, coded_width = 0, coded_height = 0;
    uint32_t fps = 60;
    RcMode rc = RcMode::Cqp;
    uint8_t init_qp = 26;
    bool full_range = true;
};

struct FrameParams {
    FrameKind kind = FrameKind::Normal;
    bool force_idr = false;
    uint8_t qp = 26;
};

struct EncodedFrame {
    std::span<const uint8_t> data; // valid until the next encode() / configure()
    bool keyframe = false;
    bool refinement = false;
    uint8_t qp = 0;
    uint64_t encode_us = 0;
};

class IEncoder {
  public:
    virtual ~IEncoder() = default;
    // May be called again (cold path): rebuilds every VA object; the next frame is an IDR.
    virtual Result<void> configure(const EncoderConfig &) = 0;
    virtual Result<EncodedFrame> encode(VASurfaceID nv12, const FrameParams &) = 0;
    virtual void request_idr() = 0; // not thread-safe: call from the capture thread
    // True before the first frame, after request_idr() and after any encode error.
    virtual bool idr_pending() const = 0;
};

} // namespace maya
