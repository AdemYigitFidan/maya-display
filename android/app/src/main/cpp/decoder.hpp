#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include <media/NdkMediaCodec.h>

#include "core/au_pool.hpp"
#include "core/decoder_policy.hpp"
#include "core/event.hpp"
#include "core/spsc_queue.hpp"
#include "core/stats.hpp"

struct ANativeWindow;

namespace maya::client {

struct DecoderParams {
    std::string name, fallback_name;
    uint16_t w = 0, h = 0;
    uint8_t color_range = 1; // protocol value (0 limited, 1 full)
};

struct DecoderEvents {
    virtual ~DecoderEvents() = default;
    virtual void on_decoder_idr_needed(uint32_t reason) = 0;
};

// Async HEVC decoder (AMediaCodec). NDK callbacks only record state and signal; all codec calls
// and AuSlot releases happen on the "decoder-worker" thread.
class Decoder {
  public:
    Decoder(AuPool &pool, AuQueue &queue, Event &au_ready, Stats &stats, DecoderEvents &events);
    ~Decoder();
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;

    bool start(const DecoderParams &params, ANativeWindow *out_window);
    void stop(); // idempotent; joins the worker, then releases any queued slots
    // Releases every queued slot. Call only while the worker is not running (after stop()).
    void drain_queue();

    std::atomic<uint32_t> errors{0}, recoveries{0};

  private:
    static void on_input(AMediaCodec *, void *ud, int32_t index);
    static void on_output(AMediaCodec *, void *ud, int32_t index, AMediaCodecBufferInfo *info);
    static void on_format(AMediaCodec *, void *ud, AMediaFormat *fmt);
    static void on_error(AMediaCodec *, void *ud, media_status_t err, int32_t action,
                         const char *detail);

    AMediaCodec *build_codec();
    AMediaCodec *try_create(const std::string &name, bool use_priority);
    void destroy_codec();
    void worker_main();
    void handle_error();
    void pump_input();
    void reset_inputs();
    void drop_slot(AuSlot *s);

    AuPool &pool_;
    AuQueue &queue_;
    Event &au_ready_;
    Stats &stats_;
    DecoderEvents &events_;

    DecoderParams params_;
    ANativeWindow *window_ = nullptr;
    AMediaCodec *codec_ = nullptr; // worker-owned while running
    RecoveryPolicy policy_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    bool started_ = false;

    SpscQueue<int32_t, 32> free_in_; // producer: NDK callback thread, consumer: worker
    int32_t held_idx_ = -1; // worker-only: free input index waiting for an AU
    std::atomic<bool> error_pending_{false};
    std::atomic<bool> error_fatal_{false};
};

} // namespace maya::client
