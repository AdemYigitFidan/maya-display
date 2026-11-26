#pragma once
#include <va/va.h>
#include <va/va_drmcommon.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

#include "frame_converter.hpp"
#include "va_context.hpp"

namespace maya {

struct ConverterConfig {
    uint32_t width, height, coded_width, coded_height;
    bool full_range = true;
};

// Colour ranges used by the VPP pass. The input is always a desktop RGB scanout (full range);
// only the NV12 output range follows the stream's full_range flag.
struct VppRanges {
    uint8_t input, output;
};
VppRanges vpp_color_ranges(bool full_range_out);

// DRM fourcc -> VA fourcc (XR24->BGRX, AR24->BGRA, XB24->RGBX, AB24->RGBA).
std::optional<uint32_t> va_fourcc_for_drm(uint32_t drm_fourcc);

// Pure: builds a DRM_PRIME_2 descriptor for a single-object, single-layer frame.
// Note: descriptor.fourcc is the VA fourcc, layers[0].drm_format the DRM fourcc.
Result<void> fill_prime2_descriptor(const CapturedFrame &f, uint32_t object_size,
                                    VADRMPRIMESurfaceDescriptor &out);

// Zero-copy import of the KMS scanout dmabuf (cached per fb_id) + VPP BT.709 RGB->NV12 into a
// pool of 3 NV12 surfaces. Everything happens synchronously inside the to_nv12 call.
class VaDmabufConverter final : public IFrameConverter {
  public:
    static Result<std::unique_ptr<VaDmabufConverter>> create(VaContext &va,
                                                             const ConverterConfig &cfg);
    ~VaDmabufConverter() override;
    VaDmabufConverter(const VaDmabufConverter &) = delete;
    VaDmabufConverter &operator=(const VaDmabufConverter &) = delete;

    Result<VASurfaceID> to_nv12(const CapturedFrame &f) override;
    void on_evict(uint32_t fb_id) override;
    ConvertTiming last_timing() const override { return timing_; }

    uint64_t imports() const { return imports_; }
    uint64_t evictions() const { return evictions_; }
    size_t cached() const { return cached_; }

  private:
    static constexpr size_t kPool = 3;
    static constexpr size_t kCache = 8;
    struct Slot {
        uint32_t fb_id = 0;
        VASurfaceID surface = VA_INVALID_SURFACE;
        uint64_t stamp = 0;
    };
    VaDmabufConverter(VADisplay dpy, const ConverterConfig &cfg) : dpy_(dpy), cfg_(cfg) {}
    Result<VASurfaceID> import_frame(const CapturedFrame &f);
    Slot *find(uint32_t fb_id);

    VADisplay dpy_;
    ConverterConfig cfg_;
    VAConfigID config_ = VA_INVALID_ID;
    VAContextID context_ = VA_INVALID_ID;
    std::array<VASurfaceID, kPool> pool_{};
    size_t pool_used_ = 0, next_ = 0;
    std::array<Slot, kCache> cache_{};
    size_t cached_ = 0;
    uint64_t clock_ = 0, imports_ = 0, evictions_ = 0;
    ConvertTiming timing_{};
};

} // namespace maya
