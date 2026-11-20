// HEVC Annex-B parsing helpers used by the test tools (not by the product host).
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace maya::tools {

struct Nal {
    std::size_t offset; // includes the 3- or 4-byte start code
    std::size_t size;   // up to the next NAL's offset (or end of input)
    uint8_t type;       // HEVC nal_unit_type (0..63)
};

struct AccessUnit {
    std::size_t offset;
    std::size_t size;
    bool irap;           // contains an IRAP picture (nal types 16..23)
    bool has_param_sets; // contains VPS/SPS/PPS
};

// Splits at start codes (00 00 01, optionally preceded by a zero byte). Bytes before the first
// start code are ignored.
std::vector<Nal> split_nals_hevc(std::span<const uint8_t> data);

// Groups NALs into access units. The result covers the whole input without gaps: the first AU
// starts at offset 0 and the sizes sum to data.size().
std::vector<AccessUnit> split_aus_hevc(std::span<const uint8_t> data);

} // namespace maya::tools
