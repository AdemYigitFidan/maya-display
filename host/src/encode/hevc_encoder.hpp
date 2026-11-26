#pragma once
#include <memory>

#include "encoder.hpp"
#include "hevc_headers.hpp"
#include "va_context.hpp"

namespace maya {

// coded_* = coded_size(w, h); fps 60, init_qp 26, full range.
EncoderConfig make_encoder_config(uint32_t w, uint32_t h);

// Sequence parameters from the config and the raw VA feature / block-size attributes
// (VAConfigAttribValEncHEVCFeatures / VAConfigAttribValEncHEVCBlockSizes values).
HevcSeq make_hevc_seq(const EncoderConfig &, uint32_t hevc_features, uint32_t hevc_block_sizes);

// HEVC Main on VCN4: low-delay P, one reference, no B, one slice, CQP with per-frame QP.
std::unique_ptr<IEncoder> make_hevc_encoder(VaContext &);

} // namespace maya
