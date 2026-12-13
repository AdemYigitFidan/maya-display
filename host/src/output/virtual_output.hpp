#pragma once
#include <xcb/xcb.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config.hpp"
#include "drm_device.hpp"
#include "mutter_display_config.hpp"
#include "randr.hpp"
#include "result.hpp"

namespace maya {

// "DP-5" -> "DisplayPort-4" (amdgpu X11 naming); "" when it cannot be mapped.
std::string randr_name_for(std::string_view drm_name);

// Minimum gap between a disable() and the next enable(). On 2026-12-12 rapid repeated toggling of
// the forced output (no cooldown) made GNOME Shell assert in its logical-monitor bookkeeping and
// left a black screen; a single disable only logs 3 harmless assertions (spikes D-G,
// docs/olcumler/ekler/s08/characterize/). 5 s lets Mutter finish removing the monitor.
inline constexpr std::chrono::milliseconds kReenableCooldown{5000};

// Microseconds enable() still has to wait; 0 when no disable happened or the gap has passed.
// Pure, so the arithmetic is unit-testable with an injected clock.
uint64_t cooldown_remaining_us(std::optional<uint64_t> last_disable_us, uint64_t now_us,
                               uint64_t gap_us);

// Minimum time the output stays enabled before disable() may run: Mutter is still configuring it.
inline constexpr std::chrono::milliseconds kMinEnabledTime{2000};

struct VirtualOutputDeps {
    std::string connector, status_path;
    std::unique_ptr<IRandr> randr;
    // Mutter D-Bus client. null = RandR fallback mode (non-GNOME session; also the unit-test
    // default).
    std::unique_ptr<IDisplayConfig> display_config;
    uint32_t wanted_width = 0, wanted_height = 0; // 0 = preferred mode
    std::chrono::milliseconds poll_interval{100}, connect_timeout{3000}, mutter_grace{1500};
    std::chrono::milliseconds activate_timeout{3000}; // CRTC active after Mutter apply / RandR off
    std::chrono::milliseconds cooldown = kReenableCooldown;
    std::chrono::milliseconds min_enabled = kMinEnabledTime;
    // Directory for the cross-process enable/disable stamps (see output_stamp.hpp); empty = no
    // persistence. create(cfg, ...) fills in $XDG_RUNTIME_DIR/maya-mirror.
    std::string stamp_dir;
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

    // `stop` (optional) aborts the cooldown / polling waits with ECANCELED.
    Result<void> enable(const std::atomic<bool> *stop = nullptr);
    Result<void> disable();
    // Switches the output to w x h: Mutter ApplyMonitorsConfig (same layout, other mode id) or,
    // only when D-Bus is unavailable, the RandR fallback. Waits until the new mode is current.
    Result<void> set_mode(uint32_t w, uint32_t h);
    bool connected() const; // reads sysfs status
    Result<std::vector<Mode>> modes();
    Result<Mode> current_mode();
    Result<void> set_tearfree(bool on);
    std::string randr_name() const;

    // True when the RandR event concerns this output (or is screen-wide). Pure parse,
    // no X round trip: safe to call from the capture thread.
    bool event_relevant(const xcb_generic_event_t &ev) const;
    // Re-reads the current mode (GetScreenResourcesCurrent: X round trips, may block)
    // and fires the mode-change callback when it changed. Call from a worker thread,
    // never from the capture thread (see RandrEventWorker).
    void refresh_mode();
    // Synchronous convenience: event_relevant() + refresh_mode() on the calling thread.
    void on_randr_event(const xcb_generic_event_t &ev);
    // The callback runs on whichever thread calls refresh_mode()/on_randr_event()
    // (the RandrEventWorker thread in the daemon); it must be thread-safe and must not
    // call back into set_mode_change_callback() from inside itself. It is invoked
    // without VirtualOutput's internal lock held. Thread-safety of VirtualOutput:
    // the cached mode and the callback are mutex-guarded; the IRandr is only used
    // through its own thread-safe xcb connection.
    void set_mode_change_callback(std::function<void(const Mode &)> cb);

  private:
    Result<void> enable_impl(const std::atomic<bool> *stop, bool &wrote_on);
    Result<void> disable_impl(bool force);
    struct Impl;
    explicit VirtualOutput(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace maya
