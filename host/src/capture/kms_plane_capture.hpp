#pragma once
#include <cstdint>
#include <optional>

#include "drm_device.hpp"
#include "fb_cache.hpp"
#include "result.hpp"

namespace maya {

struct Rect {
    uint32_t x, y, w, h;
};

// dmabuf_fd is owned by the FbCache and is valid until the cache evicts or
// clears it (FrameLoop guarantees: for the duration of the on_frame call).
// Consumers that want to keep it must dup() it.
struct CapturedFrame {
    uint32_t fb_id;
    int dmabuf_fd;
    uint32_t width, height, fourcc;
    uint64_t modifier;
    uint32_t num_planes;
    uint32_t pitch[4], offset[4];
    Rect src;
    uint64_t t_vblank_us;
};

// Exports the KMS primary plane's current framebuffer as a dmabuf without
// copying pixels. Requires CAP_SYS_ADMIN (drmModeGetFB2 handles). Move-only;
// must not outlive the DrmDevice whose fd it borrows.
class KmsPlaneCapture {
  public:
    static Result<KmsPlaneCapture> create(DrmDevice &dev, const KmsPath &path);

    KmsPlaneCapture(KmsPlaneCapture &&) noexcept = default;
    KmsPlaneCapture &operator=(KmsPlaneCapture &&) = delete;
    KmsPlaneCapture(const KmsPlaneCapture &) = delete;
    KmsPlaneCapture &operator=(const KmsPlaneCapture &) = delete;

    // nullopt when the plane's fb_id equals the last successfully captured one.
    // last_fb_id is only updated on success, so errors retry on the next vblank.
    Result<std::optional<CapturedFrame>> poll(uint64_t t_vblank_us);
    Result<uint32_t> peek_fb_id();                               // GetPlane only
    Result<CapturedFrame> capture_current(uint64_t t_vblank_us); // yields even if fb unchanged
    void invalidate(); // clears the cache and the last fb_id
    FbCache &cache() { return cache_; }
    uint32_t last_gem_handle() const { return last_gem_handle_; } // leak tests only

  private:
    KmsPlaneCapture(int fd, uint32_t plane_id) : fd_(fd), plane_id_(plane_id) {}
    Result<Rect> read_src_rect();

    int fd_; // borrowed from DrmDevice
    uint32_t plane_id_;
    uint32_t src_prop_ids_[4]{}; // SRC_X/Y/W/H property ids, resolved once in create()
    FbCache cache_;
    uint32_t last_fb_id_ = 0;
    uint32_t last_gem_handle_ = 0;
};

} // namespace maya
