#include "annexb.hpp"

namespace maya::tools {

namespace {
constexpr uint8_t kVps = 32, kSps = 33, kPps = 34, kAud = 35, kPrefixSei = 39;
constexpr uint8_t kFirstIrap = 16, kLastIrap = 23;
} // namespace

std::vector<Nal> split_nals_hevc(std::span<const uint8_t> d) {
    std::vector<Nal> nals;
    const std::size_t n = d.size();
    std::size_t i = 0;
    while (i + 3 <= n) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            std::size_t sc_len = (i > 0 && d[i - 1] == 0) ? 4 : 3;
            std::size_t off = i + 3 - sc_len;
            if (!nals.empty())
                nals.back().size = off - nals.back().offset;
            uint8_t type = (i + 3 < n) ? static_cast<uint8_t>((d[i + 3] >> 1) & 0x3f) : 0;
            nals.push_back(Nal{off, 0, type});
            i += 3;
        } else {
            ++i;
        }
    }
    if (!nals.empty())
        nals.back().size = n - nals.back().offset;
    return nals;
}

std::vector<AccessUnit> split_aus_hevc(std::span<const uint8_t> d) {
    std::vector<AccessUnit> aus;
    const auto nals = split_nals_hevc(d);
    if (nals.empty())
        return aus;

    bool cur_has_vcl = false;
    auto start_au = [&](std::size_t offset) {
        if (!aus.empty())
            aus.back().size = offset - aus.back().offset;
        aus.push_back(AccessUnit{offset, 0, false, false});
        cur_has_vcl = false;
    };

    for (const Nal &nal : nals) {
        const bool first = aus.empty();
        if (nal.type < 32) {
            // first_slice_segment_in_pic_flag is the MSB of the byte after the 2-byte NAL header.
            const std::size_t flag_pos = nal.offset + (d[nal.offset + 2] == 1 ? 3 : 4) + 2;
            const bool first_slice = flag_pos < d.size() && (d[flag_pos] & 0x80) != 0;
            if (first)
                start_au(0);
            else if (first_slice && cur_has_vcl)
                start_au(nal.offset);
            cur_has_vcl = true;
            if (nal.type >= kFirstIrap && nal.type <= kLastIrap)
                aus.back().irap = true;
        } else if ((nal.type >= kVps && nal.type <= kAud) || nal.type == kPrefixSei) {
            // AU boundary rule: a parameter set / AUD / prefix SEI that follows a VCL NAL starts a
            // new AU. This is valid for our encoder output, which never emits parameter sets
            // mid-picture (between slices of one picture).
            // Start of a new picture's leading chain (unless still in the chain of this AU).
            if (first)
                start_au(0);
            else if (cur_has_vcl)
                start_au(nal.offset);
            if (nal.type >= kVps && nal.type <= kPps)
                aus.back().has_param_sets = true;
        } else if (first) {
            start_au(0); // suffix SEI / EOS / EOB / other NALs belong to the current AU
        }
    }
    aus.back().size = d.size() - aus.back().offset;
    return aus;
}

} // namespace maya::tools
