#include "corrupt.hpp"

#include <algorithm>
#include <cstddef>

#include "annexb.hpp"

namespace maya::tools {

namespace {
constexpr std::size_t kNalHeaderSize = 2;
constexpr std::size_t kSliceDamage = 12;
constexpr std::size_t kTruncateKeep = 8;
} // namespace

bool corrupt_au(std::vector<uint8_t> &au, CorruptKind kind) {
    for (const Nal &n : split_nals_hevc(au)) {
        if (n.type >= 32)
            continue;
        // Start code is 00 00 01 or 00 00 00 01.
        const std::size_t sc = (n.size > 2 && au[n.offset + 2] == 1) ? 3 : 4;
        const std::size_t payload = n.offset + sc + kNalHeaderSize;
        const std::size_t end = n.offset + n.size;
        if (payload > end)
            continue; // malformed: no room for a NAL header
        if (kind == CorruptKind::Slice) {
            const std::size_t stop = std::min(payload + kSliceDamage, end);
            std::fill(au.begin() + static_cast<std::ptrdiff_t>(payload),
                      au.begin() + static_cast<std::ptrdiff_t>(stop), uint8_t{0xFF});
        } else {
            au.resize(std::min(payload + kTruncateKeep, au.size()));
        }
        return true;
    }
    return false;
}

} // namespace maya::tools
