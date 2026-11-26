// Deliberate bitstream damage for exercising client error recovery (test tools only).
#pragma once
#include <cstdint>
#include <vector>

namespace maya::tools {

enum class CorruptKind { Slice, Truncate };

// Damages the first VCL NAL (type < 32) of an Annex-B access unit.
//   Slice:    the 12 bytes after the 2-byte NAL header become 0xFF (clamped to the NAL end);
//             start code, NAL header and total size are preserved.
//   Truncate: the AU is cut so that 8 payload bytes remain after the first VCL NAL header.
// Returns false and leaves the AU unchanged when it has no VCL NAL.
bool corrupt_au(std::vector<uint8_t> &au, CorruptKind kind);

} // namespace maya::tools
