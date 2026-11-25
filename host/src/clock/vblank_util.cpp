#include "vblank_util.hpp"

#include <xf86drm.h>

#include <cerrno>

namespace maya {

unsigned vblank_type_flags(uint32_t crtc_index) {
    if (crtc_index == 0)
        return 0;
    if (crtc_index == 1)
        return static_cast<unsigned>(DRM_VBLANK_SECONDARY);
    return (crtc_index << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK;
}

std::optional<uint64_t> vblank_retry_delay_us(int err, uint64_t elapsed_us) {
    if (err == EBUSY && elapsed_us <= 2'000'000)
        return 50'000;
    return std::nullopt;
}

} // namespace maya
