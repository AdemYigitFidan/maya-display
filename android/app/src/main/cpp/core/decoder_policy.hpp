#pragma once

#include <cstdint>

#include "maya_proto.h"

namespace maya::client {

// Protocol color_range (0 limited, 1 full) -> MediaFormat KEY_COLOR_RANGE
// (1 = COLOR_RANGE_FULL, 2 = COLOR_RANGE_LIMITED). Unknown values map to FULL.
inline int32_t android_color_range(uint8_t proto_range) noexcept {
    return proto_range == 0 ? 2 : 1;
}

// True when a new CONFIG needs the decoder (and output surface) to be rebuilt.
inline bool config_requires_rebuild(const MayaConfig &a, const MayaConfig &b) noexcept {
    return a.enc_w != b.enc_w || a.enc_h != b.enc_h || a.codec_fourcc != b.codec_fourcc ||
           a.color_range != b.color_range || a.color_standard != b.color_standard;
}

// Pure error-recovery state machine (no I/O, time is passed in).
class RecoveryPolicy {
  public:
    enum class Action { None, Flush, Recreate };

    static constexpr uint64_t kEscalateWindowUs = 2'000'000;
    static constexpr int kEscalateCount = 3;
    static constexpr uint64_t kMinIdrIntervalUs = 200'000;
    static constexpr uint64_t kReminderIntervalUs = 1'000'000;

    Action on_error(uint64_t now_us, bool fatal) noexcept {
        need_key_ = true;
        pending_ = true;
        idr_reason_ = MAYA_IDR_REASON_DECODER_ERROR;
        if (count_ == 0 || now_us - window_start_us_ > kEscalateWindowUs) {
            window_start_us_ = now_us;
            count_ = 0;
        }
        ++count_;
        if (fatal || count_ >= kEscalateCount) {
            count_ = 0;
            return Action::Recreate;
        }
        return Action::Flush;
    }

    // True when a REQUEST_IDR should be sent now. Right after an error/start the 200 ms rate
    // limit applies; while still waiting for a keyframe it re-reminds every 1000 ms.
    bool should_request_idr(uint64_t now_us) noexcept {
        const uint64_t interval = (pending_ || !need_key_) ? kMinIdrIntervalUs : kReminderIntervalUs;
        if (have_last_ && now_us - last_idr_us_ < interval)
            return false;
        have_last_ = true;
        last_idr_us_ = now_us;
        pending_ = false;
        return true;
    }

    // False: discard this AU (waiting for a keyframe).
    bool allow_au(bool keyframe) noexcept {
        if (!need_key_)
            return true;
        if (!keyframe)
            return false;
        need_key_ = false;
        return true;
    }

    // Undo an allow_au(true) whose AU could not actually be submitted.
    void require_key() noexcept { need_key_ = true; }

    bool need_key() const noexcept { return need_key_; }

    // Reason (MAYA_IDR_REASON_*) for the next REQUEST_IDR: the start reason until an error
    // occurs, DECODER_ERROR afterwards.
    uint32_t idr_reason() const noexcept { return idr_reason_; }

    void reset_for_start(uint32_t start_reason) noexcept {
        need_key_ = true;
        pending_ = true;
        count_ = 0;
        have_last_ = false;
        idr_reason_ = start_reason;
    }

  private:
    bool need_key_ = true;
    bool pending_ = true;
    bool have_last_ = false;
    uint32_t idr_reason_ = MAYA_IDR_REASON_START;
    int count_ = 0;
    uint64_t window_start_us_ = 0;
    uint64_t last_idr_us_ = 0;
};

} // namespace maya::client
