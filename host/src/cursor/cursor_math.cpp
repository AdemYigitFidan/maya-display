#include "cursor_math.hpp"

#include <algorithm>

namespace maya {

std::optional<Point> map_cursor(int root_x, int root_y, Rect output_rect, Size logical,
                                Size encoded) {
    if (logical.w == 0 || logical.h == 0)
        return std::nullopt;
    const int64_t dx = static_cast<int64_t>(root_x) - static_cast<int64_t>(output_rect.x);
    const int64_t dy = static_cast<int64_t>(root_y) - static_cast<int64_t>(output_rect.y);
    if (dx < 0 || dy < 0 || dx >= static_cast<int64_t>(output_rect.w) ||
        dy >= static_cast<int64_t>(output_rect.h))
        return std::nullopt;
    return Point{static_cast<int32_t>(dx * static_cast<int64_t>(encoded.w) /
                                      static_cast<int64_t>(logical.w)),
                 static_cast<int32_t>(dy * static_cast<int64_t>(encoded.h) /
                                      static_cast<int64_t>(logical.h))};
}

uint32_t unpremultiply_argb(uint32_t p) {
    const uint32_t a = p >> 24;
    if (a == 0)
        return 0;
    if (a == 255)
        return p;
    uint32_t out = a << 24;
    for (unsigned shift : {16u, 8u, 0u}) {
        const uint32_t c = (p >> shift) & 0xFFu;
        out |= std::min<uint32_t>(255u, (c * 255u + a / 2u) / a) << shift;
    }
    return out;
}

namespace {
constexpr uint32_t kFnvPrime = 0x01000193u;
constexpr uint32_t kFnvBasis = 0x811c9dc5u;

inline uint32_t fnv_byte(uint32_t h, uint32_t b) { return (h ^ (b & 0xFFu)) * kFnvPrime; }
inline uint32_t fnv_u16(uint32_t h, uint16_t v) { return fnv_byte(fnv_byte(h, v), v >> 8); }
inline uint32_t fnv_u32(uint32_t h, uint32_t v) {
    return fnv_byte(fnv_byte(fnv_byte(fnv_byte(h, v), v >> 8), v >> 16), v >> 24);
}
} // namespace

uint32_t shape_hash(uint16_t w, uint16_t h, int16_t hot_x, int16_t hot_y,
                    std::span<const uint32_t> px) {
    uint32_t x = kFnvBasis;
    x = fnv_u16(x, w);
    x = fnv_u16(x, h);
    x = fnv_u16(x, static_cast<uint16_t>(hot_x));
    x = fnv_u16(x, static_cast<uint16_t>(hot_y));
    for (uint32_t p : px)
        x = fnv_u32(x, p);
    return x;
}

MotionCoalescer::Decision MotionCoalescer::on_motion(uint64_t now_us) {
    using Act = Decision::Act;
    if (armed_)
        return {Act::Nothing, 0};
    if (!have_last_ || now_us - last_query_us_ >= kIntervalUs) {
        have_last_ = true;
        last_query_us_ = now_us;
        return {Act::QueryNow, 0};
    }
    armed_ = true;
    return {Act::ArmUntil, last_query_us_ + kIntervalUs};
}

MotionCoalescer::Decision MotionCoalescer::on_timer(uint64_t now_us) {
    armed_ = false;
    have_last_ = true;
    last_query_us_ = now_us;
    return {Decision::Act::QueryNow, 0};
}

} // namespace maya
