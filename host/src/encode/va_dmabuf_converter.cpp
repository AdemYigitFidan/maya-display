#include "va_dmabuf_converter.hpp"

#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "clock.hpp"
#include "log.hpp"

namespace maya {
namespace {

constexpr uint32_t kDrmXr24 = 0x34325258, kDrmAr24 = 0x34325241, kDrmXb24 = 0x34324258,
                   kDrmAb24 = 0x34324241;

Error va_err(const char *what, VAStatus st) {
    return Err(EIO, std::string(what) + " failed: " + vaErrorStr(st));
}

std::string hex32(uint32_t v) {
    char b[11];
    std::snprintf(b, sizeof b, "0x%08x", v);
    return b;
}

uint32_t elapsed_us(uint64_t t0) { return static_cast<uint32_t>(now_us() - t0); }

} // namespace

VppRanges vpp_color_ranges(bool full_range_out) {
    return {VA_SOURCE_RANGE_FULL,
            static_cast<uint8_t>(full_range_out ? VA_SOURCE_RANGE_FULL : VA_SOURCE_RANGE_REDUCED)};
}

std::optional<uint32_t> va_fourcc_for_drm(uint32_t drm_fourcc) {
    switch (drm_fourcc) {
    case kDrmXr24:
        return VA_FOURCC_BGRX;
    case kDrmAr24:
        return VA_FOURCC_BGRA;
    case kDrmXb24:
        return VA_FOURCC_RGBX;
    case kDrmAb24:
        return VA_FOURCC_RGBA;
    default:
        return std::nullopt;
    }
}

Result<void> fill_prime2_descriptor(const CapturedFrame &f, uint32_t object_size,
                                    VADRMPRIMESurfaceDescriptor &out) {
    const auto va_fcc = va_fourcc_for_drm(f.fourcc);
    if (!va_fcc)
        return Err(ENOTSUP, "unsupported DRM fourcc 0x" + hex32(f.fourcc));
    if (f.num_planes != 1)
        return Err(ENOTSUP, "only single-plane scanout buffers are supported (num_planes=" +
                                std::to_string(f.num_planes) + ")");
    std::memset(&out, 0, sizeof out);
    out.fourcc = *va_fcc; // VA fourcc here, DRM fourcc in layers[0].drm_format
    out.width = f.width;
    out.height = f.height;
    out.num_objects = 1;
    out.objects[0].fd = f.dmabuf_fd;
    out.objects[0].size = object_size;
    out.objects[0].drm_format_modifier = f.modifier;
    out.num_layers = 1;
    out.layers[0].drm_format = f.fourcc;
    out.layers[0].num_planes = 1;
    out.layers[0].object_index[0] = 0;
    out.layers[0].offset[0] = f.offset[0];
    out.layers[0].pitch[0] = f.pitch[0];
    return Ok();
}

Result<std::unique_ptr<VaDmabufConverter>> VaDmabufConverter::create(VaContext &va,
                                                                     const ConverterConfig &cfg) {
    if (cfg.width == 0 || cfg.height == 0 || cfg.coded_width < cfg.width ||
        cfg.coded_height < cfg.height)
        return Err(EINVAL, "invalid converter size");
    std::unique_ptr<VaDmabufConverter> c(new VaDmabufConverter(va.display(), cfg));
    // On any failure below the destructor releases what was created so far.
    VAStatus st =
        vaCreateConfig(c->dpy_, VAProfileNone, VAEntrypointVideoProc, nullptr, 0, &c->config_);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaCreateConfig(VideoProc)", st);
    st = vaCreateSurfaces(c->dpy_, VA_RT_FORMAT_YUV420, cfg.coded_width, cfg.coded_height,
                          c->pool_.data(), static_cast<unsigned>(kPool), nullptr, 0);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaCreateSurfaces(NV12 pool)", st);
    c->pool_used_ = kPool;
    st = vaCreateContext(c->dpy_, c->config_, static_cast<int>(cfg.coded_width),
                         static_cast<int>(cfg.coded_height), VA_PROGRESSIVE, c->pool_.data(),
                         static_cast<int>(kPool), &c->context_);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaCreateContext(VPP)", st);
    return c;
}

VaDmabufConverter::~VaDmabufConverter() {
    if (!dpy_)
        return;
    if (context_ != VA_INVALID_ID)
        vaDestroyContext(dpy_, context_);
    for (Slot &s : cache_)
        if (s.surface != VA_INVALID_SURFACE)
            vaDestroySurfaces(dpy_, &s.surface, 1);
    if (pool_used_ > 0)
        vaDestroySurfaces(dpy_, pool_.data(), static_cast<int>(pool_used_));
    if (config_ != VA_INVALID_ID)
        vaDestroyConfig(dpy_, config_);
}

VaDmabufConverter::Slot *VaDmabufConverter::find(uint32_t fb_id) {
    for (Slot &s : cache_)
        if (s.surface != VA_INVALID_SURFACE && s.fb_id == fb_id)
            return &s;
    return nullptr;
}

Result<VASurfaceID> VaDmabufConverter::import_frame(const CapturedFrame &f) {
    const auto va_fcc = va_fourcc_for_drm(f.fourcc);
    if (!va_fcc)
        return Err(ENOTSUP, "unsupported scanout fourcc");
    off_t sz = ::lseek(f.dmabuf_fd, 0, SEEK_END);
    const uint32_t size =
        sz > 0 ? static_cast<uint32_t>(sz) : f.pitch[0] * f.height; // cold path only
    VADRMPRIMESurfaceDescriptor d;
    if (auto r = fill_prime2_descriptor(f, size, d); !r.ok())
        return r.error();

    VASurfaceAttrib at[3];
    std::memset(at, 0, sizeof at);
    at[0].type = VASurfaceAttribMemoryType;
    at[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[0].value.type = VAGenericValueTypeInteger;
    at[0].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    at[1].type = VASurfaceAttribExternalBufferDescriptor;
    at[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[1].value.type = VAGenericValueTypePointer;
    at[1].value.value.p = &d;
    at[2].type = VASurfaceAttribPixelFormat;
    at[2].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[2].value.type = VAGenericValueTypeInteger;
    at[2].value.value.i = static_cast<int>(*va_fcc);

    VASurfaceID s = VA_INVALID_SURFACE;
    const VAStatus st = vaCreateSurfaces(dpy_, VA_RT_FORMAT_RGB32, f.width, f.height, &s, 1, at, 3);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaCreateSurfaces(DRM_PRIME_2 import)", st);

    // Free slot, else evict the least recently used entry.
    Slot *slot = nullptr;
    for (Slot &c : cache_)
        if (c.surface == VA_INVALID_SURFACE) {
            slot = &c;
            break;
        }
    if (!slot) {
        slot = &cache_[0];
        for (Slot &c : cache_)
            if (c.stamp < slot->stamp)
                slot = &c;
        vaDestroySurfaces(dpy_, &slot->surface, 1);
        ++evictions_;
        --cached_;
    }
    slot->fb_id = f.fb_id;
    slot->surface = s;
    slot->stamp = ++clock_;
    ++cached_;
    ++imports_;
    return s;
}

Result<VASurfaceID> VaDmabufConverter::to_nv12(const CapturedFrame &f) {
    timing_ = {};
    if (f.src.w != cfg_.width || f.src.h != cfg_.height)
        return Err(EINVAL, "capture source rect " + std::to_string(f.src.w) + "x" +
                               std::to_string(f.src.h) + " != converter size " +
                               std::to_string(cfg_.width) + "x" + std::to_string(cfg_.height));

    VASurfaceID in;
    if (Slot *s = find(f.fb_id)) {
        s->stamp = ++clock_;
        in = s->surface;
    } else {
        const uint64_t t0 = now_us();
        auto r = import_frame(f);
        if (!r.ok())
            return r.error();
        in = r.value();
        timing_.import_us = elapsed_us(t0);
    }

    const VASurfaceID out = pool_[next_];
    const uint64_t t0 = now_us();
    VARectangle src{static_cast<int16_t>(f.src.x), static_cast<int16_t>(f.src.y),
                    static_cast<uint16_t>(f.src.w), static_cast<uint16_t>(f.src.h)};
    VARectangle dst{0, 0, static_cast<uint16_t>(cfg_.width), static_cast<uint16_t>(cfg_.height)};
    VAProcPipelineParameterBuffer pp;
    std::memset(&pp, 0, sizeof pp);
    pp.surface = in;
    pp.surface_region = &src;
    pp.surface_color_standard = VAProcColorStandardBT709;
    pp.output_region = &dst;
    pp.output_background_color = 0xff000000;
    pp.output_color_standard = VAProcColorStandardBT709;
    const VppRanges ranges = vpp_color_ranges(cfg_.full_range);
    pp.input_color_properties.color_range = ranges.input;
    pp.output_color_properties.color_range = ranges.output;

    VABufferID buf = VA_INVALID_ID;
    VAStatus st =
        vaCreateBuffer(dpy_, context_, VAProcPipelineParameterBufferType, sizeof pp, 1, &pp, &buf);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaCreateBuffer(VPP)", st);
    st = vaBeginPicture(dpy_, context_, out);
    if (st == VA_STATUS_SUCCESS) {
        st = vaRenderPicture(dpy_, context_, &buf, 1);
        const VAStatus end = vaEndPicture(dpy_, context_);
        if (st == VA_STATUS_SUCCESS)
            st = end;
    }
    vaDestroyBuffer(dpy_, buf);
    if (st != VA_STATUS_SUCCESS)
        return va_err("VPP submit", st);
    st = vaSyncSurface(dpy_, out);
    if (st != VA_STATUS_SUCCESS)
        return va_err("vaSyncSurface(VPP)", st);
    timing_.vpp_us = elapsed_us(t0);
    next_ = (next_ + 1) % kPool;
    return out;
}

void VaDmabufConverter::on_evict(uint32_t fb_id) {
    Slot *s = find(fb_id);
    if (!s)
        return;
    vaDestroySurfaces(dpy_, &s->surface, 1);
    *s = Slot{};
    --cached_;
    ++evictions_;
}

} // namespace maya
