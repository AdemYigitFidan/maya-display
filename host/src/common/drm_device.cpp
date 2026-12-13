#include "drm_device.hpp"

#include <fcntl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

namespace maya {

namespace fs = std::filesystem;

namespace {

constexpr const char *kDrmClassDir = "/sys/class/drm";
constexpr unsigned long kVendorAmd = 0x1002;

bool is_card_name(const std::string &n) {
    if (n.size() < 5 || n.compare(0, 4, "card") != 0)
        return false;
    return std::all_of(n.begin() + 4, n.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::vector<std::string> sorted_entries(const fs::path &dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        out.push_back(it->path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

bool read_vendor(const fs::path &p, unsigned long &v) {
    std::ifstream f(p);
    std::string s;
    if (!f || !(f >> s))
        return false;
    char *end = nullptr;
    v = std::strtoul(s.c_str(), &end, 16);
    return end != s.c_str();
}

template <class T> struct DrmFree;
template <> struct DrmFree<drmModeRes> {
    void operator()(drmModeRes *p) const { drmModeFreeResources(p); }
};
template <> struct DrmFree<drmModeConnector> {
    void operator()(drmModeConnector *p) const { drmModeFreeConnector(p); }
};
template <> struct DrmFree<drmModeEncoder> {
    void operator()(drmModeEncoder *p) const { drmModeFreeEncoder(p); }
};
template <> struct DrmFree<drmModePlaneRes> {
    void operator()(drmModePlaneRes *p) const { drmModeFreePlaneResources(p); }
};
template <> struct DrmFree<drmModePlane> {
    void operator()(drmModePlane *p) const { drmModeFreePlane(p); }
};
template <> struct DrmFree<drmModeObjectProperties> {
    void operator()(drmModeObjectProperties *p) const { drmModeFreeObjectProperties(p); }
};
template <> struct DrmFree<drmModePropertyRes> {
    void operator()(drmModePropertyRes *p) const { drmModeFreeProperty(p); }
};
template <class T> using DrmPtr = std::unique_ptr<T, DrmFree<T>>;

// Real libdrm-backed implementation of IKmsResources.
class DrmKmsResources : public IKmsResources {
  public:
    // probe=false uses drmModeGetConnectorCurrent (no DDC/AUX re-read).
    explicit DrmKmsResources(int fd, bool probe = true) : fd_(fd), probe_(probe) {}

    std::vector<KmsConnector> connectors() const override {
        std::vector<KmsConnector> out;
        DrmPtr<drmModeRes> res(drmModeGetResources(fd_));
        if (!res)
            return out;
        for (int i = 0; i < res->count_connectors; i++) {
            DrmPtr<drmModeConnector> c(probe_
                                           ? drmModeGetConnector(fd_, res->connectors[i])
                                           : drmModeGetConnectorCurrent(fd_, res->connectors[i]));
            if (!c)
                continue;
            const char *type = drmModeGetConnectorTypeName(c->connector_type);
            out.push_back(
                {c->connector_id,
                 std::string(type ? type : "Unknown") + "-" + std::to_string(c->connector_type_id),
                 c->encoder_id});
        }
        return out;
    }

    uint32_t encoder_crtc(uint32_t encoder_id) const override {
        DrmPtr<drmModeEncoder> e(drmModeGetEncoder(fd_, encoder_id));
        return e ? e->crtc_id : 0;
    }

    std::vector<uint32_t> crtcs() const override {
        std::vector<uint32_t> out;
        DrmPtr<drmModeRes> res(drmModeGetResources(fd_));
        if (res)
            out.assign(res->crtcs, res->crtcs + res->count_crtcs);
        return out;
    }

    std::vector<KmsPlane> planes() const override {
        std::vector<KmsPlane> out;
        DrmPtr<drmModePlaneRes> pres(drmModeGetPlaneResources(fd_));
        if (!pres)
            return out;
        for (uint32_t i = 0; i < pres->count_planes; i++) {
            uint32_t id = pres->planes[i];
            DrmPtr<drmModePlane> pl(drmModeGetPlane(fd_, id));
            if (!pl)
                continue;
            out.push_back({id, plane_is_primary(id), pl->crtc_id, pl->possible_crtcs});
        }
        return out;
    }

  private:
    bool plane_is_primary(uint32_t id) const {
        DrmPtr<drmModeObjectProperties> pr(
            drmModeObjectGetProperties(fd_, id, DRM_MODE_OBJECT_PLANE));
        if (!pr)
            return false;
        for (uint32_t i = 0; i < pr->count_props; i++) {
            DrmPtr<drmModePropertyRes> p(drmModeGetProperty(fd_, pr->props[i]));
            if (p && std::strcmp(p->name, "type") == 0)
                return pr->prop_values[i] == DRM_PLANE_TYPE_PRIMARY;
        }
        return false;
    }

    int fd_;
    bool probe_;
};

} // namespace

Result<KmsPath> resolve_kms_path(const IKmsResources &res, std::string_view connector_name) {
    const auto conns = res.connectors();
    const auto it = std::find_if(conns.begin(), conns.end(),
                                 [&](const KmsConnector &c) { return c.name == connector_name; });
    if (it == conns.end())
        return Err(ENOENT, "DRM connector " + std::string(connector_name) + " not found");

    const uint32_t crtc_id = it->encoder_id ? res.encoder_crtc(it->encoder_id) : 0;
    if (!crtc_id)
        return Err(ENODEV, "connector " + std::string(connector_name) +
                               " has no active CRTC; enable the output first");

    const auto crtcs = res.crtcs();
    const auto ci = std::find(crtcs.begin(), crtcs.end(), crtc_id);
    if (ci == crtcs.end())
        return Err(ENODEV, "CRTC of connector " + std::string(connector_name) +
                               " is not in the resource list; enable the output again");
    const auto crtc_index = static_cast<uint32_t>(ci - crtcs.begin());

    uint32_t pick = 0, fallback = 0;
    for (const KmsPlane &p : res.planes()) {
        if (!p.primary)
            continue;
        if (p.crtc_id == crtc_id) {
            pick = p.id;
            break;
        }
        if (!fallback && crtc_index < 32 && (p.possible_crtcs & (1u << crtc_index)))
            fallback = p.id;
    }
    if (!pick)
        pick = fallback;
    if (!pick)
        return Err(ENOENT, "no primary plane for CRTC " + std::to_string(crtc_id));
    return KmsPath{it->id, crtc_id, crtc_index, pick};
}

Result<std::string> select_amd_card(const std::string &drm_class_dir, std::string_view connector) {
    std::error_code ec;
    for (const std::string &name : sorted_entries(drm_class_dir)) {
        if (!is_card_name(name))
            continue;
        unsigned long vendor = 0;
        if (!read_vendor(fs::path(drm_class_dir) / name / "device" / "vendor", vendor) ||
            vendor != kVendorAmd)
            continue;
        if (fs::exists(fs::path(drm_class_dir) / (name + "-" + std::string(connector)), ec))
            return name;
    }
    return Err(ENODEV, "no AMD DRM card with connector " + std::string(connector) + " under " +
                           drm_class_dir);
}

Result<std::string> find_render_node_name(const std::string &drm_class_dir, std::string_view card) {
    const fs::path dir = fs::path(drm_class_dir) / std::string(card) / "device" / "drm";
    for (const std::string &name : sorted_entries(dir))
        if (name.compare(0, 7, "renderD") == 0)
            return name;
    return Err(ENOENT, "no render node for " + std::string(card));
}

Result<DrmDevice> DrmDevice::open_amd_with_connector(std::string_view connector_name) {
    auto card = select_amd_card(kDrmClassDir, connector_name);
    if (!card)
        return card.error();
    const std::string &name = card.value();

    UniqueFd fd(::open(("/dev/dri/" + name).c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK));
    if (!fd)
        return Err(errno, "open /dev/dri/" + name + ": " + std::strerror(errno));
    if (drmSetClientCap(fd.get(), DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) != 0)
        return Err(errno,
                   "DRM_CLIENT_CAP_UNIVERSAL_PLANES failed: " + std::string(std::strerror(errno)));
    if (drmSetClientCap(fd.get(), DRM_CLIENT_CAP_ATOMIC, 1) != 0)
        return Err(errno, "DRM_CLIENT_CAP_ATOMIC failed: " + std::string(std::strerror(errno)));

    std::string render;
    if (auto r = find_render_node_name(kDrmClassDir, name))
        render = "/dev/dri/" + r.value();
    return DrmDevice(std::move(fd), name, std::move(render), std::string(connector_name));
}

std::string DrmDevice::sysfs_card_path() const { return std::string(kDrmClassDir) + "/" + card_; }
std::string DrmDevice::render_node_path() const { return render_; }

Result<KmsPath> DrmDevice::resolve(std::string_view connector_name) const {
    return resolve_kms_path(DrmKmsResources(fd_.get()), connector_name);
}

Result<KmsPath> DrmDevice::resolve_current(std::string_view connector_name) const {
    return resolve_kms_path(DrmKmsResources(fd_.get(), false), connector_name);
}

} // namespace maya
