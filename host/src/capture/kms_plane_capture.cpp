#include "kms_plane_capture.hpp"

#include <fcntl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace maya {
namespace {

template <class T> struct Free;
template <> struct Free<drmModePlane> {
    void operator()(drmModePlane *p) const { drmModeFreePlane(p); }
};
template <> struct Free<drmModeFB2> {
    void operator()(drmModeFB2 *p) const { drmModeFreeFB2(p); }
};
template <> struct Free<drmModeObjectProperties> {
    void operator()(drmModeObjectProperties *p) const { drmModeFreeObjectProperties(p); }
};
template <> struct Free<drmModePropertyRes> {
    void operator()(drmModePropertyRes *p) const { drmModeFreeProperty(p); }
};
template <class T> using Ptr = std::unique_ptr<T, Free<T>>;

Error errno_err(const char *what) {
    const int e = errno;
    return Err(e, std::string(what) + ": " + std::strerror(e));
}

} // namespace

Result<KmsPlaneCapture> KmsPlaneCapture::create(DrmDevice &dev, const KmsPath &path) {
    if (path.primary_plane_id == 0)
        return Err(EINVAL, "KmsPlaneCapture: no primary plane");
    KmsPlaneCapture cap(dev.fd(), path.primary_plane_id);
    Ptr<drmModeObjectProperties> props(
        drmModeObjectGetProperties(cap.fd_, cap.plane_id_, DRM_MODE_OBJECT_PLANE));
    if (!props)
        return errno_err("drmModeObjectGetProperties");
    static constexpr const char *kNames[4] = {"SRC_X", "SRC_Y", "SRC_W", "SRC_H"};
    bool found[4]{};
    for (uint32_t i = 0; i < props->count_props; ++i) {
        Ptr<drmModePropertyRes> p(drmModeGetProperty(cap.fd_, props->props[i]));
        if (!p)
            continue;
        for (size_t k = 0; k < 4; ++k) {
            if (std::strcmp(p->name, kNames[k]) == 0) {
                cap.src_prop_ids_[k] = props->props[i];
                found[k] = true;
            }
        }
    }
    if (!(found[0] && found[1] && found[2] && found[3]))
        return Err(ENOTSUP, "plane SRC_X/Y/W/H properties not found");
    return cap;
}

Result<uint32_t> KmsPlaneCapture::peek_fb_id() {
    Ptr<drmModePlane> plane(drmModeGetPlane(fd_, plane_id_));
    if (!plane)
        return errno_err("drmModeGetPlane");
    return plane->fb_id;
}

Result<Rect> KmsPlaneCapture::read_src_rect() {
    Ptr<drmModeObjectProperties> props(
        drmModeObjectGetProperties(fd_, plane_id_, DRM_MODE_OBJECT_PLANE));
    if (!props)
        return errno_err("drmModeObjectGetProperties");
    uint64_t v[4]{};
    bool found[4]{};
    for (uint32_t i = 0; i < props->count_props; ++i) {
        for (size_t k = 0; k < 4; ++k) {
            if (props->props[i] == src_prop_ids_[k]) {
                v[k] = props->prop_values[i];
                found[k] = true;
            }
        }
    }
    if (!(found[0] && found[1] && found[2] && found[3]))
        return Err(ENOENT, "plane SRC_X/Y/W/H values missing");
    // SRC_* are 16.16 fixed point.
    return Rect{static_cast<uint32_t>(v[0] >> 16), static_cast<uint32_t>(v[1] >> 16),
                static_cast<uint32_t>(v[2] >> 16), static_cast<uint32_t>(v[3] >> 16)};
}

Result<CapturedFrame> KmsPlaneCapture::capture_current(uint64_t t_vblank_us) {
    uint32_t fb_id = 0;
    {
        Ptr<drmModePlane> plane(drmModeGetPlane(fd_, plane_id_));
        if (!plane)
            return errno_err("drmModeGetPlane");
        fb_id = plane->fb_id;
    }
    if (fb_id == 0)
        return Err(ENOENT, "plane has no framebuffer");

    if (!cache_.find(fb_id)) {
        Ptr<drmModeFB2> fb(drmModeGetFB2(fd_, fb_id));
        if (!fb)
            return errno_err("drmModeGetFB2");

        // Distinct non-zero GEM handles; each must be closed exactly once.
        std::vector<uint32_t> handles;
        for (uint32_t h : fb->handles) {
            if (h != 0 && std::find(handles.begin(), handles.end(), h) == handles.end())
                handles.push_back(h);
        }
        auto close_all = [&] {
            for (uint32_t h : handles)
                drmCloseBufferHandle(fd_, h);
        };
        if (handles.empty())
            return Err(EPERM, "CAP_SYS_ADMIN required (run host/scripts/dev-setcap.sh)");
        if (handles.size() > 1) {
            close_all();
            return Err(ENOTSUP, "multi-buffer framebuffer: TearFree must be on");
        }

        uint32_t populated = 0;
        for (uint32_t i = 1; i < 4; ++i)
            if (fb->handles[i] != 0 || fb->pitches[i] != 0)
                ++populated;
        if (populated > 0) {
            char mod[32];
            std::snprintf(mod, sizeof mod, "0x%llx",
                          static_cast<unsigned long long>(
                              (fb->flags & DRM_MODE_FB_MODIFIERS) ? fb->modifier : 0));
            close_all();
            return Err(ENOTSUP, std::string("multi-plane framebuffer (modifier ") + mod +
                                    "): TearFree must be on");
        }

        FbMeta meta;
        meta.width = fb->width;
        meta.height = fb->height;
        meta.fourcc = fb->pixel_format;
        meta.modifier = (fb->flags & DRM_MODE_FB_MODIFIERS) ? fb->modifier : 0;
        uint32_t n = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            meta.pitch[i] = fb->pitches[i];
            meta.offset[i] = fb->offsets[i];
            if (fb->handles[i] != 0)
                n = i + 1;
        }
        meta.num_planes = n;

        last_gem_handle_ = handles.front();
        int dmabuf = -1;
        const int rc = drmPrimeHandleToFD(fd_, handles.front(), DRM_CLOEXEC, &dmabuf);
        const int saved = errno;
        close_all(); // success and failure alike
        if (rc != 0) {
            const int code = (rc < -1) ? -rc : (saved != 0 ? saved : EIO);
            return Err(code, std::string("drmPrimeHandleToFD: ") + std::strerror(code));
        }
        cache_.insert(fb_id, dmabuf, meta);
    }

    const FbCache::Entry *e = cache_.find(fb_id);
    if (!e)
        return Err(EIO, "framebuffer cache lost entry"); // capacity 0 guard
    auto src = read_src_rect();
    if (!src.ok())
        return src.error();

    CapturedFrame f{};
    f.fb_id = fb_id;
    f.dmabuf_fd = e->fd;
    f.width = e->meta.width;
    f.height = e->meta.height;
    f.fourcc = e->meta.fourcc;
    f.modifier = e->meta.modifier;
    f.num_planes = e->meta.num_planes;
    std::copy(std::begin(e->meta.pitch), std::end(e->meta.pitch), f.pitch);
    std::copy(std::begin(e->meta.offset), std::end(e->meta.offset), f.offset);
    f.src = src.value();
    f.t_vblank_us = t_vblank_us;
    return f;
}

Result<std::optional<CapturedFrame>> KmsPlaneCapture::poll(uint64_t t_vblank_us) {
    auto id = peek_fb_id();
    if (!id.ok())
        return id.error();
    if (id.value() == last_fb_id_)
        return std::optional<CapturedFrame>{};
    auto f = capture_current(t_vblank_us);
    if (!f.ok())
        return f.error();
    last_fb_id_ = f.value().fb_id;
    return std::optional<CapturedFrame>{f.value()};
}

void KmsPlaneCapture::invalidate() {
    cache_.clear();
    last_fb_id_ = 0;
}

} // namespace maya
