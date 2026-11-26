#pragma once
#include <va/va.h>

#include <cstdint>

#include "kms_plane_capture.hpp"
#include "result.hpp"

namespace maya {

struct ConvertTiming {
    uint32_t import_us = 0; // > 0 only on a frame with a new fb_id
    uint32_t vpp_us = 0;
};

// Turns a captured RGB scanout frame into an NV12 VA surface.
class IFrameConverter {
  public:
    virtual ~IFrameConverter() = default;
    // The returned surface stays valid until the next to_nv12 call.
    virtual Result<VASurfaceID> to_nv12(const CapturedFrame &) = 0;
    virtual void on_evict(uint32_t fb_id) = 0;
    virtual ConvertTiming last_timing() const = 0;
};

} // namespace maya
