#pragma once
#include <va/va.h>

#include <cstdint>
#include <string>

#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

// Raw vaGetConfigAttributes values (VA_ATTRIB_NOT_SUPPORTED = attribute missing).
struct VaRawAttribs {
    bool has_hevc_enc = false, has_av1_enc = false, has_vpp = false;
    uint32_t rate_control = 0, packed_headers = 0, max_frame_size = 0, quality_range = 0,
             hevc_features = 0, hevc_block_sizes = 0;
};

struct VaCaps {
    bool hevc_enc = false, av1_enc = false;
    bool packed_headers_seq = false, packed_headers_slice = false;
    bool cqp = false, vbr = false, vpp = false, max_frame_size = false;
    uint32_t quality_range = 0, hevc_features = 0, hevc_block_sizes = 0;
    std::string vendor;
    int va_major = 0, va_minor = 0;
};

// Pure: turn raw attribute values into booleans (VA_ATTRIB_NOT_SUPPORTED -> false / 0).
VaCaps decode_va_caps(const VaRawAttribs &raw);

// Pure: Err naming the first missing capability the encoder needs.
Result<void> check_encode_requirements(const VaCaps &caps);

// Owns the render-node fd and the VADisplay. Move-only; vaTerminate + close on destruction.
class VaContext {
  public:
    static Result<VaContext> open(const std::string &render_node);

    VaContext(VaContext &&o) noexcept;
    VaContext &operator=(VaContext &&o) noexcept;
    VaContext(const VaContext &) = delete;
    VaContext &operator=(const VaContext &) = delete;
    ~VaContext();

    VADisplay display() const { return dpy_; }
    const VaCaps &caps() const { return caps_; }

  private:
    VaContext(UniqueFd fd, VADisplay dpy, VaCaps caps)
        : fd_(std::move(fd)), dpy_(dpy), caps_(std::move(caps)) {}
    void terminate() noexcept;

    UniqueFd fd_;
    VADisplay dpy_ = nullptr;
    VaCaps caps_;
};

} // namespace maya
