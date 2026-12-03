#include "va_context.hpp"

#include <va/va_drm.h>

#include <fcntl.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "log.hpp"

namespace maya {
namespace {

bool supported(uint32_t v) { return v != VA_ATTRIB_NOT_SUPPORTED; }
uint32_t value_or_zero(uint32_t v) { return supported(v) ? v : 0u; }

bool has_entrypoint(VADisplay d, VAProfile p, VAEntrypoint e) {
    const int n = vaMaxNumEntrypoints(d);
    if (n <= 0)
        return false;
    std::vector<VAEntrypoint> eps(static_cast<size_t>(n));
    int got = 0;
    if (vaQueryConfigEntrypoints(d, p, eps.data(), &got) != VA_STATUS_SUCCESS)
        return false;
    for (int i = 0; i < got; ++i)
        if (eps[static_cast<size_t>(i)] == e)
            return true;
    return false;
}

} // namespace

VaCaps decode_va_caps(const VaRawAttribs &raw) {
    VaCaps c;
    c.hevc_enc = raw.has_hevc_enc;
    c.av1_enc = raw.has_av1_enc;
    c.vpp = raw.has_vpp;
    if (supported(raw.rate_control)) {
        c.cqp = (raw.rate_control & VA_RC_CQP) != 0;
        c.vbr = (raw.rate_control & VA_RC_VBR) != 0;
    }
    if (supported(raw.packed_headers)) {
        c.packed_headers_seq = (raw.packed_headers & VA_ENC_PACKED_HEADER_SEQUENCE) != 0;
        c.packed_headers_slice = (raw.packed_headers & VA_ENC_PACKED_HEADER_SLICE) != 0;
    }
    c.max_frame_size = supported(raw.max_frame_size) && (raw.max_frame_size & 1u) != 0;
    c.quality_range = value_or_zero(raw.quality_range);
    c.hevc_features = value_or_zero(raw.hevc_features);
    c.hevc_block_sizes = value_or_zero(raw.hevc_block_sizes);
    return c;
}

Result<void> check_encode_requirements(const VaCaps &c) {
    auto missing = [](const char *what) {
        return Result<void>(Error{ENOTSUP, std::string("VA-API driver lacks ") + what});
    };
    if (!c.hevc_enc)
        return missing("HEVC Main encode (VAProfileHEVCMain/VAEntrypointEncSlice)");
    if (!c.cqp)
        return missing("CQP rate control");
    if (!c.packed_headers_seq)
        return missing("packed sequence header support");
    if (!c.packed_headers_slice)
        return missing("packed slice header support");
    if (!c.vpp)
        return missing("VideoProc entrypoint (VAProfileNone/VAEntrypointVideoProc)");
    return Ok();
}

Result<VaContext> VaContext::open(const std::string &render_node) {
    UniqueFd fd(::open(render_node.c_str(), O_RDWR | O_CLOEXEC));
    if (!fd)
        return Error{errno, "open " + render_node + ": " + std::strerror(errno)};

    VADisplay dpy = vaGetDisplayDRM(fd.get());
    if (!dpy)
        return Error{ENODEV, "vaGetDisplayDRM failed for " + render_node};

    VaCaps caps;
    if (VAStatus st = vaInitialize(dpy, &caps.va_major, &caps.va_minor); st != VA_STATUS_SUCCESS)
        return Error{EIO, std::string("vaInitialize: ") + vaErrorStr(st)};

    // From here on the display is initialised: terminate on any failure path.
    struct Guard {
        VADisplay d;
        bool armed = true;
        ~Guard() {
            if (armed)
                vaTerminate(d);
        }
    } guard{dpy};

    if (const char *v = vaQueryVendorString(dpy))
        caps.vendor = v;

    VaRawAttribs raw;
    raw.has_hevc_enc = has_entrypoint(dpy, VAProfileHEVCMain, VAEntrypointEncSlice);
    raw.has_av1_enc = has_entrypoint(dpy, VAProfileAV1Profile0, VAEntrypointEncSlice);
    raw.has_vpp = has_entrypoint(dpy, VAProfileNone, VAEntrypointVideoProc);
    raw.rate_control = raw.packed_headers = raw.max_frame_size = raw.quality_range =
        raw.hevc_features = raw.hevc_block_sizes = VA_ATTRIB_NOT_SUPPORTED;
    if (raw.has_hevc_enc) {
        VAConfigAttrib a[] = {
            {VAConfigAttribRateControl, 0},     {VAConfigAttribEncPackedHeaders, 0},
            {VAConfigAttribMaxFrameSize, 0},    {VAConfigAttribEncQualityRange, 0},
            {VAConfigAttribEncHEVCFeatures, 0}, {VAConfigAttribEncHEVCBlockSizes, 0}};
        if (VAStatus st = vaGetConfigAttributes(dpy, VAProfileHEVCMain, VAEntrypointEncSlice, a, 6);
            st != VA_STATUS_SUCCESS)
            return Error{EIO, std::string("vaGetConfigAttributes: ") + vaErrorStr(st)};
        raw.rate_control = a[0].value;
        raw.packed_headers = a[1].value;
        raw.max_frame_size = a[2].value;
        raw.quality_range = a[3].value;
        raw.hevc_features = a[4].value;
        raw.hevc_block_sizes = a[5].value;
    }
    const std::string vendor = std::move(caps.vendor);
    const int maj = caps.va_major, min = caps.va_minor;
    caps = decode_va_caps(raw);
    caps.vendor = vendor;
    caps.va_major = maj;
    caps.va_minor = min;

    MAYA_LOG(LogLevel::Info, "va", "driver \"%s\", VA-API %d.%d", caps.vendor.c_str(),
             caps.va_major, caps.va_minor);
    MAYA_LOG(LogLevel::Info, "va",
             "caps: hevc_enc=%d av1_enc=%d vpp=%d cqp=%d vbr=%d packed_seq=%d packed_slice=%d "
             "max_frame_size=%d quality_range=%u",
             caps.hevc_enc, caps.av1_enc, caps.vpp, caps.cqp, caps.vbr, caps.packed_headers_seq,
             caps.packed_headers_slice, caps.max_frame_size, caps.quality_range);

    guard.armed = false;
    return VaContext(std::move(fd), dpy, std::move(caps));
}

VaContext::VaContext(VaContext &&o) noexcept
    : fd_(std::move(o.fd_)), dpy_(std::exchange(o.dpy_, nullptr)), caps_(std::move(o.caps_)) {}

VaContext &VaContext::operator=(VaContext &&o) noexcept {
    if (this != &o) {
        terminate();
        fd_ = std::move(o.fd_);
        dpy_ = std::exchange(o.dpy_, nullptr);
        caps_ = std::move(o.caps_);
    }
    return *this;
}

VaContext::~VaContext() { terminate(); }

void VaContext::terminate() noexcept {
    if (dpy_) {
        vaTerminate(dpy_);
        dpy_ = nullptr;
    }
    fd_.reset();
}

} // namespace maya
