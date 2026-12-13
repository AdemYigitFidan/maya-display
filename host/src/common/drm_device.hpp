#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

struct KmsPath {
    uint32_t connector_id, crtc_id, crtc_index, primary_plane_id;
};
struct KmsConnector {
    uint32_t id;
    std::string name; // e.g. "DP-5"
    uint32_t encoder_id;
};
struct KmsPlane {
    uint32_t id;
    bool primary;
    uint32_t crtc_id;
    uint32_t possible_crtcs;
};

// Abstraction over the DRM mode-setting queries so path resolution is unit-testable.
struct IKmsResources {
    virtual ~IKmsResources() = default;
    virtual std::vector<KmsConnector> connectors() const = 0;
    virtual uint32_t encoder_crtc(uint32_t encoder_id) const = 0; // 0 = none
    virtual std::vector<uint32_t> crtcs() const = 0;              // index = crtc_index
    virtual std::vector<KmsPlane> planes() const = 0;
};

Result<KmsPath> resolve_kms_path(const IKmsResources &res, std::string_view connector_name);

// Picks the first AMD (vendor 0x1002) card under `drm_class_dir` that owns `connector`
// ("card2" for connector "DP-5" if <dir>/card2-DP-5 exists).
Result<std::string> select_amd_card(const std::string &drm_class_dir, std::string_view connector);
// Finds the "renderD*" node name belonging to `card`.
Result<std::string> find_render_node_name(const std::string &drm_class_dir, std::string_view card);

class DrmDevice {
  public:
    static Result<DrmDevice> open_amd_with_connector(std::string_view connector_name);

    DrmDevice(DrmDevice &&) noexcept = default;
    DrmDevice &operator=(DrmDevice &&) noexcept = default;
    DrmDevice(const DrmDevice &) = delete;
    DrmDevice &operator=(const DrmDevice &) = delete;

    int fd() const { return fd_.get(); }
    std::string sysfs_card_path() const;  // "/sys/class/drm/cardX"
    std::string render_node_path() const; // "/dev/dri/renderDN", empty if none
    std::string card_node_path() const { return "/dev/dri/" + card_; } // "/dev/dri/cardX"
    std::string connector_name() const { return connector_; }
    Result<KmsPath> resolve(std::string_view connector_name) const;
    // Same, but drmModeGetConnectorCurrent: never re-probes (DDC/AUX) the connector. Use in polls.
    Result<KmsPath> resolve_current(std::string_view connector_name) const;

  private:
    DrmDevice(UniqueFd fd, std::string card, std::string render, std::string connector)
        : fd_(std::move(fd)), card_(std::move(card)), render_(std::move(render)),
          connector_(std::move(connector)) {}

    UniqueFd fd_;
    std::string card_, render_, connector_;
};

} // namespace maya
