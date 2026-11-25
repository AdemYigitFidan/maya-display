#pragma once

#include <cstdint>

namespace maya::client {

// A free codec input-buffer index tagged with the codec generation it was issued in.
// The generation is bumped before every flush/recreate so indices from the previous codec
// state can be recognised and discarded without ever clearing the queue after start().
inline constexpr uint64_t kNoInputIndex = ~0ull;

inline uint64_t pack_input_index(int32_t index, uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation) << 32) | static_cast<uint32_t>(index);
}
inline int32_t unpack_input_index(uint64_t packed) noexcept {
    return static_cast<int32_t>(static_cast<uint32_t>(packed));
}
inline uint32_t unpack_input_generation(uint64_t packed) noexcept {
    return static_cast<uint32_t>(packed >> 32);
}
inline bool input_index_current(uint64_t packed, uint32_t generation) noexcept {
    return packed != kNoInputIndex && unpack_input_generation(packed) == generation;
}

} // namespace maya::client
