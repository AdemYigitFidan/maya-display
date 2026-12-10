#pragma once
#include <cstdint>
#include <optional>
#include <span>

#include "kms_plane_capture.hpp" // Rect

namespace maya {

struct Point {
    int32_t x, y;
};
struct Size {
    uint32_t w, h;
};

// Maps a root-window pointer position to encoded-frame coordinates of the virtual output.
// nullopt when the pointer is outside output_rect (or logical has a zero side).
// Integer math in int64, truncating toward zero: (p - origin) * encoded / logical.
std::optional<Point> map_cursor(int root_x, int root_y, Rect output_rect, Size logical,
                                Size encoded);

// XFixes delivers premultiplied ARGB; the protocol carries straight ARGB.
// a=0 -> 0; a=255 -> unchanged; otherwise c = min(255, (c*255 + a/2) / a).
uint32_t unpremultiply_argb(uint32_t p);

// FNV-1a 32 over w, h, hot_x, hot_y (little-endian 16-bit each), then the pixels (LE u32).
uint32_t shape_hash(uint16_t w, uint16_t h, int16_t hot_x, int16_t hot_y,
                    std::span<const uint32_t> px);

// Limits pointer-position queries to <= 120 Hz with a trailing edge: a motion inside the
// interval arms a single timer for the interval end; further motions are absorbed.
class MotionCoalescer {
  public:
    static constexpr uint64_t kIntervalUs = 8333;
    struct Decision {
        enum class Act { QueryNow, ArmUntil, Nothing } act;
        uint64_t at_us; // valid for ArmUntil
    };
    Decision on_motion(uint64_t now_us);
    Decision on_timer(uint64_t now_us);

  private:
    bool have_last_ = false;
    bool armed_ = false;
    uint64_t last_query_us_ = 0;
};

} // namespace maya
