#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "maya_proto.h"

namespace maya::client {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

struct Uv {
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
};

// Largest rectangle with the source aspect ratio that fits in dst, centered.
inline Rect aspect_fit(int src_w, int src_h, int dst_w, int dst_h) noexcept {
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return Rect{};
    // Compare src_w/src_h with dst_w/dst_h using 64-bit cross products.
    const int64_t lhs = static_cast<int64_t>(src_w) * dst_h;
    const int64_t rhs = static_cast<int64_t>(dst_w) * src_h;
    int w, h;
    if (lhs >= rhs) { // source is wider (or equal): fill width
        w = dst_w;
        h = static_cast<int>((static_cast<int64_t>(dst_w) * src_h + src_w / 2) / src_w);
    } else {
        h = dst_h;
        w = static_cast<int>((static_cast<int64_t>(dst_h) * src_w + src_h / 2) / src_h);
    }
    w = std::min(w, dst_w);
    h = std::min(h, dst_h);
    return Rect{(dst_w - w) / 2, (dst_h - h) / 2, w, h};
}

inline bool is_one_to_one(int src_w, int src_h, Rect r) noexcept {
    return r.w == src_w && r.h == src_h;
}

// Crop rectangle (right/bottom exclusive) to texture coordinates. Edges that lie strictly inside
// the buffer are pulled in by half a texel (when `inset`) so bilinear filtering cannot read the
// padding.
inline Uv crop_to_uv(int cl, int ct, int cr, int cb, int buf_w, int buf_h,
                       bool inset = true) noexcept {
    if (buf_w <= 0 || buf_h <= 0)
        return Uv{};
    const float bw = static_cast<float>(buf_w), bh = static_cast<float>(buf_h);
    const float h = inset ? 0.5f : 0.0f; // NEAREST 1:1 needs exact texel edges
    Uv uv;
    uv.u0 = cl > 0 ? (static_cast<float>(cl) + h) / bw : 0.0f;
    uv.v0 = ct > 0 ? (static_cast<float>(ct) + h) / bh : 0.0f;
    uv.u1 = cr < buf_w ? (static_cast<float>(cr) - h) / bw : 1.0f;
    uv.v1 = cb < buf_h ? (static_cast<float>(cb) - h) / bh : 1.0f;
    return uv;
}

// Cursor sprite rectangle in viewport pixels. pos is in logical (host) pixels, the hotspot is
// subtracted before scaling. Invisible cursor -> empty rectangle.
inline Rect cursor_rect(const MayaCursorPos &pos, int w, int h, int hot_x, int hot_y, int logical_w,
                        int logical_h, Rect fit) noexcept {
    if (pos.visible == 0 || logical_w <= 0 || logical_h <= 0 || w <= 0 || h <= 0)
        return Rect{};
    auto scale = [](int64_t v, int64_t num, int64_t den) {
        const int64_t n = v * num;
        return static_cast<int>(n >= 0 ? (n + den / 2) / den : -((-n + den / 2) / den));
    };
    Rect r;
    r.x = fit.x + scale(static_cast<int64_t>(pos.x) - hot_x, fit.w, logical_w);
    r.y = fit.y + scale(static_cast<int64_t>(pos.y) - hot_y, fit.h, logical_h);
    r.w = std::max(1, scale(w, fit.w, logical_w));
    r.h = std::max(1, scale(h, fit.h, logical_h));
    return r;
}

// Memory order B,G,R,A (little-endian ARGB32) -> R,G,B,A. Converts min(sizes)/4 pixels.
inline void argb_to_rgba(std::span<const uint8_t> argb, std::span<uint8_t> rgba) noexcept {
    const size_t n = std::min(argb.size(), rgba.size()) / 4;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t b = argb[i * 4], g = argb[i * 4 + 1], r = argb[i * 4 + 2], a = argb[i * 4 + 3];
        rgba[i * 4] = r;
        rgba[i * 4 + 1] = g;
        rgba[i * 4 + 2] = b;
        rgba[i * 4 + 3] = a;
    }
}

} // namespace maya::client
