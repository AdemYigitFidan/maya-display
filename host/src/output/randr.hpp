#pragma once
#include <xcb/xcb.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "result.hpp"

namespace maya {

struct Mode {
    uint32_t id;
    uint16_t width, height;
    double refresh_hz;
    bool preferred;
};

struct OutputInfo {
    std::string name;
    bool connected;
    bool crtc_active;
    int32_t x, y;
    std::optional<Mode> current_mode;
    std::vector<Mode> modes;
};

// Seam over xcb-randr so VirtualOutput is unit-testable with a fake.
struct IRandr {
    virtual ~IRandr() = default;
    virtual Result<std::vector<OutputInfo>> list_outputs() = 0; // re-probes
    // Cheap variant (GetScreenResourcesCurrent: cached config, no hardware re-probe,
    // no rescan). Used when handling RandR events. Default: list_outputs().
    virtual Result<std::vector<OutputInfo>> list_outputs_current() { return list_outputs(); }
    virtual Result<void> enable_output(std::string_view name, uint32_t mode_id, int32_t x,
                                       int32_t y) = 0;
    virtual Result<void> disable_output(std::string_view name) = 0; // RandR --off equivalent
    virtual Result<void> set_enum_property(std::string_view name, std::string_view prop,
                                           std::string_view value) = 0;
    // Output name for RandR notify events about an output, "*" when unknown/screen-wide.
    virtual std::optional<std::string> output_changed(const xcb_generic_event_t &) = 0;
};

// `conn` is a request/reply connection owned by the caller; it must outlive the result.
std::unique_ptr<IRandr> make_xcb_randr(xcb_connection_t *conn);

} // namespace maya
