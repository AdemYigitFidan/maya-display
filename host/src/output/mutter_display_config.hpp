#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "result.hpp"

namespace maya {

// Plain structs mirroring org.gnome.Mutter.DisplayConfig GetCurrentState (parsed in one place).
struct DcMode {
    std::string id; // e.g. "2944x1840@59.949"
    uint32_t width = 0, height = 0;
    double refresh = 0;
    bool preferred = false, current = false;
};
struct DcMonitor {
    std::string connector; // e.g. "DisplayPort-4"
    std::vector<DcMode> modes;
};
struct DcLogical {
    int32_t x = 0, y = 0;
    double scale = 1.0;
    uint32_t transform = 0;
    bool primary = false;
    std::vector<std::string> connectors;
};
struct DcState {
    uint32_t serial = 0;
    std::vector<DcMonitor> monitors;
    std::vector<DcLogical> logical;
};

// One logical monitor of an ApplyMonitorsConfig request: signature (iiduba(ssa{sv})).
struct DcApplyLogical {
    int32_t x = 0, y = 0;
    double scale = 1.0;
    uint32_t transform = 0;
    bool primary = false;
    std::vector<std::pair<std::string, std::string>> monitors; // (connector, mode id)
};

// Seam over the Mutter D-Bus API so VirtualOutput is unit-testable with a fake.
// Error codes: ENOTCONN = D-Bus itself is unavailable (bus/connection/no such service); any other
// code (EIO, ...) means Mutter answered and rejected the call (e.g. stale serial).
struct IDisplayConfig {
    virtual ~IDisplayConfig() = default;
    virtual Result<DcState> get_current_state() = 0; // read-only, never probes hardware
    // ApplyMonitorsConfig with method 1 (temporary, never persistent).
    virtual Result<void> apply(uint32_t serial, const std::vector<DcApplyLogical> &logical) = 0;
};

// Pure config builders (unit-tested against hand-written states).
bool state_has_monitor(const DcState &s, const std::string &connector);
bool state_has_logical(const DcState &s, const std::string &connector);
// Keeps every existing logical monitor (current mode ids) and adds `connector` right of the
// right-most one at y = 0 with the existing global scale, not primary. Picks the mode matching
// wanted_w x wanted_h (0 = any), else the preferred mode, else the first.
Result<std::vector<DcApplyLogical>> build_enable_config(const DcState &s,
                                                        const std::string &connector,
                                                        uint32_t wanted_w, uint32_t wanted_h);
// Same layout as the current state, but `connector` switches to the mode of size w x h
// (ENOENT when it has none). Used for mode switches through Mutter.
Result<std::vector<DcApplyLogical>>
build_set_mode_config(const DcState &s, const std::string &connector, uint32_t w, uint32_t h);
// Current logical list without `connector` (error when nothing would remain).
Result<std::vector<DcApplyLogical>> build_disable_config(const DcState &s,
                                                         const std::string &connector);

// GIO GDBus client on a private synchronous session-bus connection (5 s call timeout, no main
// loop). Error when the session bus or org.gnome.Mutter.DisplayConfig is unavailable.
Result<std::unique_ptr<IDisplayConfig>> make_mutter_display_config();

} // namespace maya
