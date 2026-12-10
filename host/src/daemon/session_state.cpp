#include "session_state.hpp"

#include <algorithm>

namespace maya {

SessionFsm::SessionFsm(bool no_adb)
    : state_(no_adb ? SState::WaitClient : SState::WaitDevice), no_adb_(no_adb) {}

void SessionFsm::on(SEvent ev) {
    if (state_ == SState::Stopped)
        return;
    if (ev == SEvent::StopRequested) {
        stopping_ = true;
        state_ = SState::Teardown;
        return;
    }
    switch (state_) {
    case SState::WaitDevice:
        if (ev == SEvent::DeviceReady)
            state_ = SState::Reverse;
        break;
    case SState::Reverse:
        if (ev == SEvent::ReverseOk)
            state_ = SState::WaitClient;
        else if (ev == SEvent::ReverseFailed)
            state_ = SState::WaitDevice;
        break;
    case SState::WaitClient:
        if (ev == SEvent::ClientsConnected)
            state_ = SState::Handshake;
        break;
    case SState::Handshake:
        if (ev == SEvent::HelloOk)
            state_ = SState::Streaming;
        else if (ev == SEvent::HelloRejected || ev == SEvent::HandshakeTimeout)
            state_ = SState::Teardown;
        break;
    case SState::Streaming:
        if (ev == SEvent::ClientGone || ev == SEvent::ByeReceived)
            state_ = SState::Teardown;
        // ModeChanged: stays in Streaming.
        break;
    case SState::Teardown:
        if (ev == SEvent::TeardownDone)
            state_ =
                stopping_ ? SState::Stopped : (no_adb_ ? SState::WaitClient : SState::WaitDevice);
        break;
    case SState::Stopped:
        break;
    }
}

bool IdrRetryGate::allow(uint64_t now_us) {
    if (have_last_ && now_us - last_us_ < kMinGapUs && now_us >= last_us_)
        return false;
    have_last_ = true;
    last_us_ = now_us;
    return true;
}

HelloVerdict evaluate_hello(const MayaHello &hello, uint32_t enc_w, uint32_t enc_h) {
    if (hello.proto_version != MAYA_PROTO_VERSION)
        return HelloVerdict::BadVersion;
    const unsigned n = std::min<unsigned>(hello.n_codecs, MAYA_MAX_CODECS);
    bool have_hevc = false;
    for (unsigned i = 0; i < n; ++i) {
        const MayaCodecCap &c = hello.codecs[i];
        if (c.fourcc != MAYA_FOURCC_HEVC)
            continue;
        have_hevc = true;
        if (c.max_w >= enc_w && c.max_h >= enc_h)
            return HelloVerdict::Ok;
    }
    return have_hevc ? HelloVerdict::TooLarge : HelloVerdict::NoHevc;
}

} // namespace maya
