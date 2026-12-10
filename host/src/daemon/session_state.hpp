#pragma once
#include <cstdint>

#include "maya_proto.h"

namespace maya {

enum class SState { WaitDevice, Reverse, WaitClient, Handshake, Streaming, Teardown, Stopped };
enum class SEvent {
    DeviceReady,
    ReverseOk,
    ReverseFailed,
    ClientsConnected,
    HelloOk,
    HelloRejected,
    HandshakeTimeout,
    ClientGone,
    ByeReceived,
    ModeChanged,
    TeardownDone,
    StopRequested
};

// Pure session state machine. Invalid (state, event) pairs leave the state unchanged.
class SessionFsm {
  public:
    explicit SessionFsm(bool no_adb);
    void on(SEvent ev);
    SState state() const { return state_; }
    bool stopping() const { return stopping_; }

  private:
    SState state_;
    bool no_adb_;
    bool stopping_ = false;
};

// R8: after an encoder error a forced IDR is retried at most once per 100 ms, unless a frame
// succeeded in between.
class IdrRetryGate {
  public:
    bool allow(uint64_t now_us);
    void on_success() { have_last_ = false; }

  private:
    static constexpr uint64_t kMinGapUs = 100'000;
    uint64_t last_us_ = 0;
    bool have_last_ = false;
};

enum class HelloVerdict { Ok, BadVersion, NoHevc, TooLarge };
HelloVerdict evaluate_hello(const MayaHello &hello, uint32_t enc_w, uint32_t enc_h);

} // namespace maya
