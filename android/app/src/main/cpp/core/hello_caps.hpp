#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "maya_proto.h"

namespace maya::client {

struct HelloCaps {
    uint16_t android_api = 0, panel_w = 0, panel_h = 0, panel_ppi_x10 = 0;
    std::array<uint16_t, 8> refresh_x100{};
    uint8_t n_refresh = 0;
    std::array<MayaCodecCap, 8> codecs{};
    uint8_t n_codecs = 0;
    std::string decoder, decoder_fallback;
};

// Schema-specific JSON reader (arbitrary whitespace, unknown keys skipped). Required keys:
// android_api, panel_w, panel_h, panel_ppi_x10, refresh_x100, codecs, decoder.
// Arrays longer than 8 are truncated. Returns false on malformed input or a missing key.
bool parse_hello_caps(std::string_view json, HelloCaps &out);

MayaHello build_hello(const HelloCaps &caps) noexcept;
MayaPong make_pong(const MayaPing &ping, uint64_t t1_rx_us, uint64_t t2_tx_us) noexcept;

// payload = MayaCursorShape + w*h*4 bytes; w,h in [1,256].
bool validate_cursor_shape(std::span<const uint8_t> payload) noexcept;

} // namespace maya::client
