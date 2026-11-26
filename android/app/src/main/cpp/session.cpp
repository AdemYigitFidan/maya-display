#include "session.hpp"

#include <chrono>
#include <cstdio>
#include <utility>

#include <android/native_window_jni.h>

#include "core/decoder_policy.hpp"
#include "core/hello_caps.hpp"
#include "log.hpp"

namespace maya::client {

namespace {
constexpr size_t kAuSlots = 4;
constexpr size_t kAuSlotBytes = 2 * 1024 * 1024; // matches max-input-size
} // namespace

// ---- NetCallbacks adapter ----

void Session::Net::on_connected() {
    s_.connected_.store(true, std::memory_order_release);
    if (ControlClient *c = ctl.load(std::memory_order_acquire))
        c->on_connected();
}

void Session::Net::on_control_message(const proto::MessageView &m) {
    if (ControlClient *c = ctl.load(std::memory_order_acquire))
        c->on_control_message(m);
}

void Session::Net::on_tick(uint64_t now_us) {
    if (ControlClient *c = ctl.load(std::memory_order_acquire))
        c->on_tick(now_us);
}

void Session::Net::on_disconnected() {
    s_.connected_.store(false, std::memory_order_release);
    if (ControlClient *c = ctl.load(std::memory_order_acquire))
        c->on_disconnected();
    s_.handle_disconnected();
}

// ---- lifecycle ----

Session::Session() = default;

Session::~Session() {
    stop();
    if (window_ != nullptr) {
        ANativeWindow_release(window_);
        window_ = nullptr;
    }
}

bool Session::start(std::string caps_json) {
    std::lock_guard<std::mutex> lk(mu_);
    if (started_)
        return true;

    HelloCaps caps;
    if (!parse_hello_caps(caps_json, caps)) {
        MAYA_LOGE("session: HELLO caps JSON invalid");
        return false;
    }
    base_params_ = DecoderParams{};
    base_params_.name = caps.decoder;
    base_params_.fallback_name = caps.decoder_fallback;

    stats_ = std::make_unique<Stats>();
    pool_ = std::make_unique<AuPool>(kAuSlots, kAuSlotBytes);
    queue_ = std::make_unique<AuQueue>();
    renderer_ = std::make_unique<Renderer>(*stats_);
    decoder_ = std::make_unique<Decoder>(*pool_, *queue_, au_ready_, *stats_, *this);
    NetConfig net_cfg;
    net_cfg.recv_counter = &stats_->recv;
    net_ = std::make_unique<NetReader>(*pool_, *queue_, au_ready_, net_cb_, net_cfg);
    control_ = std::make_unique<ControlClient>(*net_, *stats_, *this, *renderer_,
                                               std::move(caps_json));
    control_->set_display_mode(static_cast<uint16_t>(mode_w_.load()),
                               static_cast<uint16_t>(mode_h_.load()),
                               static_cast<uint16_t>(mode_hz_.load()));

    if (!renderer_->start()) {
        MAYA_LOGE("session: renderer start failed");
        control_.reset();
        net_.reset();
        decoder_.reset();
        renderer_.reset();
        queue_.reset();
        pool_.reset();
        stats_.reset();
        return false;
    }
    if (window_ != nullptr) { // surface arrived before start: apply it now
        ANativeWindow_acquire(window_);
        renderer_->set_surface(window_);
    }

    have_config_ = false;
    decoder_running_ = false;
    connected_.store(false);
    stopping_ = false;
    started_ = true;
    net_cb_.ctl.store(control_.get(), std::memory_order_release);
    {
        std::lock_guard<std::mutex> sl(stats_mu_);
        stats_stop_ = false;
    }
    stats_thread_ = std::thread([this] { stats_thread_main(); });
    net_->start();
    MAYA_LOGI("session: started (decoder=%s fallback=%s)", base_params_.name.c_str(),
              base_params_.fallback_name.c_str());
    return true;
}

void Session::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!started_ || stopping_)
            return;
        stopping_ = true; // callbacks arriving from now on return early
        if (control_ && connected_.load(std::memory_order_acquire))
            control_->send_bye(MAYA_BYE_REASON_NORMAL);
    }
    // mu_ is released here: the net threads' callbacks take it, so they must be able to finish.
    net_->stop();
    {
        std::lock_guard<std::mutex> sl(stats_mu_);
        stats_stop_ = true;
    }
    stats_cv_.notify_all();
    if (stats_thread_.joinable())
        stats_thread_.join();

    std::lock_guard<std::mutex> lk(mu_);
    stop_decoder_locked();
    renderer_->stop();
    net_cb_.ctl.store(nullptr, std::memory_order_release);
    control_.reset();
    net_.reset();
    decoder_.reset();
    renderer_.reset();
    queue_.reset();
    pool_.reset();
    stats_.reset();
    have_config_ = false;
    connected_.store(false);
    started_ = false;
    stopping_ = false;
    MAYA_LOGI("session: stopped");
}

void Session::stop_decoder_locked() {
    if (decoder_) {
        decoder_->stop(); // joins the worker and releases queued slots
        decoder_->drain_queue();
    }
    decoder_running_ = false;
}

void Session::rebuild_decoder_locked(uint32_t idr_reason) {
    stop_decoder_locked(); // the codec must be gone before the reader is recreated
    ANativeWindow *out = renderer_->prepare_reader(config_.enc_w, config_.enc_h);
    if (out == nullptr) {
        MAYA_LOGE("session: prepare_reader(%ux%u) failed", config_.enc_w, config_.enc_h);
        return;
    }
    DecoderParams p = base_params_;
    p.w = config_.enc_w;
    p.h = config_.enc_h;
    p.color_range = config_.color_range;
    if (!decoder_->start(p, out, idr_reason)) {
        MAYA_LOGE("session: decoder start failed (%ux%u)", p.w, p.h);
        return;
    }
    decoder_running_ = true; // the decoder worker sends the first REQUEST_IDR with idr_reason
}

void Session::set_surface(JNIEnv *env, jobject surface) {
    ANativeWindow *win = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
    std::lock_guard<std::mutex> lk(mu_);
    if (win == nullptr) {
        // Surface gone: decoder first (drains the queue), then the synchronous renderer detach.
        if (renderer_) {
            stop_decoder_locked();
            renderer_->set_surface(nullptr);
        }
        if (window_ != nullptr) {
            ANativeWindow_release(window_);
            window_ = nullptr;
        }
        return;
    }
    ANativeWindow *old = window_;
    window_ = win;
    if (renderer_) {
        ANativeWindow_acquire(win); // the renderer takes ownership of its own reference
        renderer_->set_surface(win);
    }
    if (old != nullptr)
        ANativeWindow_release(old);
    if (renderer_ && !stopping_ && have_config_ && !decoder_running_)
        rebuild_decoder_locked(MAYA_IDR_REASON_START);
}

void Session::set_overlay(bool enabled) { overlay_.store(enabled, std::memory_order_relaxed); }

void Session::set_display_mode(uint16_t w, uint16_t h, uint16_t hz) {
    mode_w_.store(w);
    mode_h_.store(h);
    mode_hz_.store(hz);
    std::lock_guard<std::mutex> lk(mu_);
    if (control_)
        control_->set_display_mode(w, h, hz);
}

std::string Session::last_stats_line() {
    std::lock_guard<std::mutex> sl(stats_mu_);
    return stats_line_;
}

// ---- callbacks ----

void Session::on_config(const MayaConfig &cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!started_ || stopping_)
        return;
    renderer_->set_logical(cfg.logical_w, cfg.logical_h);
    const bool need = !have_config_ || config_requires_rebuild(config_, cfg) ||
                      (window_ != nullptr && !decoder_running_);
    config_ = cfg;
    have_config_ = true;
    if (need && window_ != nullptr)
        rebuild_decoder_locked(MAYA_IDR_REASON_CONFIG_CHANGE);
    // Without a surface the reader/decoder setup is deferred to set_surface().
}

void Session::on_decoder_idr_needed(uint32_t reason) {
    // Decoder worker thread: must not take mu_ (stop paths hold it while joining the worker).
    if (ControlClient *c = net_cb_.ctl.load(std::memory_order_acquire))
        c->request_idr(reason);
}

void Session::handle_disconnected() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!started_ || stopping_)
        return;
    // May arrive without a preceding on_connected. Drop stale AUs and force HELLO->CONFIG->IDR.
    stop_decoder_locked();
    have_config_ = false;
}

void Session::stats_thread_main() {
    std::unique_lock<std::mutex> lk(stats_mu_);
    while (!stats_stop_) {
        stats_cv_.wait_for(lk, std::chrono::seconds(1), [this] { return stats_stop_; });
        if (stats_stop_)
            break;
        MayaStats st;
        stats_->snapshot(st, 1000);
        char line[256];
        std::snprintf(line, sizeof line,
                      "STATS recv=%u dec=%u rend=%u drop=%u decode_us p50/p95=%u/%u "
                      "render_us p50/p95=%u/%u recv_swap_us p95=%u mode=%ux%u@%u",
                      st.frames_recv, st.frames_decoded, st.frames_rendered, st.frames_dropped,
                      st.decode_us_p50, st.decode_us_p95, st.render_us_p50, st.render_us_p95,
                      stats_->recv_swap_us.p95(), mode_w_.load(), mode_h_.load(), mode_hz_.load());
        stats_line_ = line;
        // While connected ControlClient already logs the same line every second.
        if (!connected_.load(std::memory_order_acquire))
            MAYA_LOGI("%s", line);
    }
}

} // namespace maya::client
