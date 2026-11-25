#pragma once
#include <cstdint>
#include <optional>

namespace maya {

// drmWaitVBlank type bits selecting the CRTC: index 0 -> none, 1 -> SECONDARY,
// n >= 2 -> HIGH_CRTC bits.
unsigned vblank_type_flags(uint32_t crtc_index);

// EBUSY is retried every 50 ms for up to 2 s after the first attempt; any other
// error (or a timeout) is fatal (nullopt).
std::optional<uint64_t> vblank_retry_delay_us(int err, uint64_t elapsed_us);

}  // namespace maya
