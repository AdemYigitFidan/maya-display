#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <jni.h>

#include "control_client.hpp"
#include "core/au_pool.hpp"
#include "core/event.hpp"
#include "core/stats.hpp"
#include "decoder.hpp"
#include "net_reader.hpp"
#include "renderer.hpp"

struct ANativeWindow;

namespace maya::client {

// Wires NetReader + ControlClient + Decoder + Renderer + Stats. Public methods are called from the
// main (JNI) thread; on_config / on_disconnected arrive on the net-control thread. `mu_` guards the
// lifecycle state. Decoder worker, render thread and NetReader threads never take `mu_`, so holding
// it across decoder/renderer calls is safe; stop() releases it before joining the net threads.
class Session : public ConfigListener, public DecoderEvents {
  public:
    Session();
    ~Session() override;

    bool start(std::string caps_json);
    void stop();
    void set_surface(JNIEnv *env, jobject surface /*nullable*/);
    void set_overlay(bool enabled);
    void set_display_mode(uint16_t w, uint16_t h, uint16_t hz);
    std::string last_stats_line();

    void on_config(const MayaConfig &cfg) override;
    void on_decoder_idr_needed(uint32_t reason) override;

  private:
    struct Net : NetCallbacks {
        explicit Net(Session &s) : s_(s) {}
        void on_connected() override;
        void on_control_message(const proto::MessageView &m) override;
        void on_tick(uint64_t now_us) override;
        void on_disconnected() override;
        Session &s_;
        std::atomic<ControlClient *> ctl{nullptr};
    };

    void handle_disconnected();
    void rebuild_decoder_locked(uint32_t idr_reason);
    void stop_decoder_locked();
    void stats_thread_main();

    Net net_cb_{*this};

    std::mutex mu_;
    bool started_ = false;
    bool stopping_ = false;
    std::atomic<bool> connected_{false};
    bool decoder_running_ = false;
    bool have_config_ = false;
    MayaConfig config_{};
    DecoderParams base_params_; // names from caps
    ANativeWindow *window_ = nullptr; // our own reference, kept across stop()/start()
    std::atomic<uint32_t> mode_w_{0}, mode_h_{0}, mode_hz_{0};
    std::atomic<bool> overlay_{false};

    std::unique_ptr<Stats> stats_;
    std::unique_ptr<AuPool> pool_;
    std::unique_ptr<AuQueue> queue_;
    Event au_ready_;
    std::unique_ptr<Renderer> renderer_;
    std::unique_ptr<Decoder> decoder_;
    std::unique_ptr<NetReader> net_;
    std::unique_ptr<ControlClient> control_;

    std::thread stats_thread_;
    std::mutex stats_mu_;
    std::condition_variable stats_cv_;
    bool stats_stop_ = false;
    std::string stats_line_;
};

} // namespace maya::client
