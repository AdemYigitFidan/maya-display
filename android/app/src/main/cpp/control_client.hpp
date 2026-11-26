#pragma once

#include <atomic>
#include <cstdint>
#include <span>
#include <string>

#include "core/clock.hpp"
#include "core/hello_caps.hpp"
#include "core/stats.hpp"
#include "net_reader.hpp"

namespace maya::client {

struct ConfigListener {
    virtual ~ConfigListener() = default;
    virtual void on_config(const MayaConfig &) = 0;
};

struct CursorSink {
    virtual ~CursorSink() = default;
    virtual void on_cursor_shape(const MayaCursorShape &, std::span<const uint8_t> argb) = 0;
    virtual void on_cursor_pos(const MayaCursorPos &) = 0;
};

// Control-channel protocol logic. Callbacks run on the control thread; request_idr/send_bye may be
// called from any thread (ControlTx::send is thread-safe).
class ControlClient : public NetCallbacks {
  public:
    ControlClient(ControlTx &tx, Stats &stats, ConfigListener &cfg, CursorSink &cursor,
                  std::string caps_json, uint64_t (*clock)() = now_us);

    void on_connected() override;
    void on_control_message(const proto::MessageView &msg) override;
    void on_tick(uint64_t now_us) override;
    void on_disconnected() override;

    void request_idr(uint32_t reason);
    void send_bye(uint32_t reason);
    // Shown in the STATS log line (mode=WxH@Hz).
    void set_display_mode(uint16_t w, uint16_t h, uint16_t hz) noexcept;

  private:
    void send_stats(uint64_t now_us);

    ControlTx &tx_;
    Stats &stats_;
    ConfigListener &cfg_;
    CursorSink &cursor_;
    std::string caps_json_;
    uint64_t (*clock_)();
    bool has_base_ = false;
    uint64_t last_stats_us_ = 0;
    std::atomic<uint32_t> mode_w_{0}, mode_h_{0}, mode_hz_{0};
};

} // namespace maya::client
