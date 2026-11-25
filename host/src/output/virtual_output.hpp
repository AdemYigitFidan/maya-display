#pragma once
#include <xcb/xcb.h>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "config.hpp"
#include "drm_device.hpp"
#include "randr.hpp"
#include "result.hpp"

namespace maya {

// "DP-5" -> "DisplayPort-4" (amdgpu X11 naming); "" when it cannot be mapped.
std::string randr_name_for(std::string_view drm_name);

struct VirtualOutputDeps {
    std::string connector, status_path;
    std::unique_ptr<IRandr> randr;
    std::chrono::milliseconds poll_interval{100}, connect_timeout{3000}, mutter_grace{1500};
};

class VirtualOutput {
  public:
    static Result<VirtualOutput> create(const Config &cfg, DrmDevice &drm, xcb_connection_t *conn);
    static Result<VirtualOutput> create(VirtualOutputDeps deps);

    VirtualOutput(VirtualOutput &&) noexcept;
    VirtualOutput &operator=(VirtualOutput &&) noexcept;
    VirtualOutput(const VirtualOutput &) = delete;
    VirtualOutput &operator=(const VirtualOutput &) = delete;
    ~VirtualOutput();

    Result<void> enable();
    Result<void> disable();
    bool connected() const; // reads sysfs status
    Result<std::vector<Mode>> modes();
    Result<Mode> current_mode();
    Result<void> set_tearfree(bool on);
    std::string randr_name() const;

    // Called from the loop thread; fires the mode-change callback when the mode changed.
    void on_randr_event(const xcb_generic_event_t &ev);
    void set_mode_change_callback(std::function<void(const Mode &)> cb);

  private:
    struct Impl;
    explicit VirtualOutput(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace maya
