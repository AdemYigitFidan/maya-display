#include "decoder.hpp"

#include <cstring>

#include <media/NdkMediaFormat.h>
#include <pthread.h>

#include "log.hpp"

namespace maya::client {

namespace {
constexpr int kWorkerWaitMs = 50;
constexpr uint64_t kRebuildRetryUs = 500'000;
} // namespace

Decoder::Decoder(AuPool &pool, AuQueue &queue, Event &au_ready, Stats &stats, DecoderEvents &events)
    : pool_(pool), queue_(queue), au_ready_(au_ready), stats_(stats), events_(events) {}

Decoder::~Decoder() { stop(); }

// ---- NDK callbacks (NDK-internal thread): record + signal only ----

void Decoder::on_input(AMediaCodec *, void *ud, int32_t index) {
    auto *d = static_cast<Decoder *>(ud);
    if (!d->free_in_.try_push(index))
        MAYA_LOGW("decoder: free input index queue full, dropping index %d", index);
    d->au_ready_.signal();
}

void Decoder::on_output(AMediaCodec *codec, void *ud, int32_t index, AMediaCodecBufferInfo *info) {
    auto *d = static_cast<Decoder *>(ud);
    const bool render = info->size > 0 && !(info->flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
    AMediaCodec_releaseOutputBuffer(codec, static_cast<size_t>(index), render);
    if (!render)
        return;
    const uint64_t t_dec = now_us();
    auto &tr = d->stats_.trace[static_cast<uint64_t>(info->presentationTimeUs) & 63];
    tr.t_decoded.store(t_dec, std::memory_order_release);
    const uint64_t t_recv = tr.t_recv.load(std::memory_order_acquire);
    if (t_recv != 0 && t_dec >= t_recv)
        d->stats_.decode_us.add(static_cast<uint32_t>(t_dec - t_recv));
    d->stats_.decoded.fetch_add(1, std::memory_order_relaxed);
}

void Decoder::on_format(AMediaCodec *, void *, AMediaFormat *) {}

void Decoder::on_error(AMediaCodec *, void *ud, media_status_t err, int32_t action,
                       const char *detail) {
    auto *d = static_cast<Decoder *>(ud);
    const bool fatal = !AMediaCodecActionCode_isRecoverable(action) &&
                       !AMediaCodecActionCode_isTransient(action);
    MAYA_LOGE("decoder error %d action=%d fatal=%d: %s", static_cast<int>(err), action, fatal,
              detail ? detail : "");
    if (fatal)
        d->error_fatal_.store(true, std::memory_order_release);
    d->error_pending_.store(true, std::memory_order_release);
    d->au_ready_.signal();
}

// ---- codec construction ----

AMediaCodec *Decoder::try_create(const std::string &name, bool use_priority) {
    AMediaCodec *c = AMediaCodec_createCodecByName(name.c_str());
    if (!c) {
        MAYA_LOGW("decoder: createCodecByName(%s) failed", name.c_str());
        return nullptr;
    }
    AMediaCodecOnAsyncNotifyCallback cb{on_input, on_output, on_format, on_error};
    if (AMediaCodec_setAsyncNotifyCallback(c, cb, this) != AMEDIA_OK) {
        AMediaCodec_delete(c);
        return nullptr;
    }
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "video/hevc");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, params_.w);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, params_.h);
    AMediaFormat_setInt32(f, "low-latency", 1);
    AMediaFormat_setInt32(f, "vdec-lowlatency", 1);
    if (use_priority)
        AMediaFormat_setInt32(f, "priority", 0);
    else
        AMediaFormat_setInt32(f, "operating-rate", 32767);
    AMediaFormat_setInt32(f, "max-input-size", 2097152);
    AMediaFormat_setInt32(f, "color-standard", 1); // BT.709
    AMediaFormat_setInt32(f, "color-range", android_color_range(params_.color_range));
    AMediaFormat_setInt32(f, "color-transfer", 3); // SDR
    const media_status_t st = AMediaCodec_configure(c, f, window_, nullptr, 0);
    AMediaFormat_delete(f);
    if (st != AMEDIA_OK) {
        MAYA_LOGW("decoder: configure(%s,%s) rejected: %d", name.c_str(),
                  use_priority ? "priority" : "operating-rate", static_cast<int>(st));
        AMediaCodec_delete(c);
        return nullptr;
    }
    if (AMediaCodec_start(c) != AMEDIA_OK) {
        MAYA_LOGW("decoder: start(%s) failed", name.c_str());
        AMediaCodec_delete(c);
        return nullptr;
    }
    MAYA_LOGI("decoder: %s started %ux%u (%s)", name.c_str(), params_.w, params_.h,
              use_priority ? "priority=0" : "operating-rate");
    return c;
}

AMediaCodec *Decoder::build_codec() {
    const std::string *names[2] = {&params_.name, &params_.fallback_name};
    for (int n = 0; n < 2; ++n) {
        if (names[n]->empty() || (n == 1 && *names[1] == *names[0]))
            continue;
        // operating-rate first; if configure rejects it, retry the same name with priority=0.
        for (int prio = 0; prio < 2; ++prio) {
            if (AMediaCodec *c = try_create(*names[n], prio == 1))
                return c;
        }
    }
    return nullptr;
}

void Decoder::destroy_codec() {
    if (!codec_)
        return;
    // Unregister first so no callback can run against a codec that is being torn down.
    AMediaCodecOnAsyncNotifyCallback none{nullptr, nullptr, nullptr, nullptr};
    AMediaCodec_setAsyncNotifyCallback(codec_, none, nullptr);
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
    codec_ = nullptr;
}

// ---- lifecycle ----

bool Decoder::start(const DecoderParams &params, ANativeWindow *out_window) {
    if (started_)
        stop();
    params_ = params;
    window_ = out_window;
    policy_.reset_for_start();
    error_pending_.store(false);
    error_fatal_.store(false);
    reset_inputs();
    codec_ = build_codec();
    if (!codec_)
        return false;
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { worker_main(); });
    started_ = true;
    return true;
}

void Decoder::stop() {
    if (!started_)
        return;
    running_.store(false, std::memory_order_release);
    au_ready_.signal();
    if (thread_.joinable())
        thread_.join();
    destroy_codec();
    drain_queue();
    started_ = false;
}

void Decoder::reset_inputs() {
    int32_t junk;
    while (free_in_.try_pop(junk)) {
    }
    held_idx_ = -1;
}

void Decoder::drain_queue() {
    AuSlot *s = nullptr;
    while (queue_.try_pop(s))
        pool_.release(s);
}

void Decoder::drop_slot(AuSlot *s) {
    stats_.dropped.fetch_add(1, std::memory_order_relaxed);
    pool_.release(s);
}

// ---- worker ----

void Decoder::worker_main() {
    pthread_setname_np(pthread_self(), "decoder-worker");
    uint64_t last_rebuild_try = 0;
    while (running_.load(std::memory_order_acquire)) {
        au_ready_.wait_for_ms(kWorkerWaitMs);
        if (!running_.load(std::memory_order_acquire))
            break;
        const uint64_t now = now_us();

        if (!codec_) { // earlier recreate failed: retry periodically, discard AUs meanwhile
            AuSlot *s = nullptr;
            while (queue_.try_pop(s))
                drop_slot(s);
            if (now - last_rebuild_try >= kRebuildRetryUs) {
                last_rebuild_try = now;
                codec_ = build_codec();
                if (codec_) {
                    policy_.on_error(now, false);
                    recoveries.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (!codec_)
                continue;
        }

        if (error_pending_.exchange(false, std::memory_order_acq_rel))
            handle_error();

        if (policy_.need_key() && policy_.should_request_idr(now))
            events_.on_decoder_idr_needed(MAYA_IDR_REASON_DECODER_ERROR);

        if (codec_)
            pump_input();
    }
}

void Decoder::handle_error() {
    errors.fetch_add(1, std::memory_order_relaxed);
    const bool fatal = error_fatal_.exchange(false, std::memory_order_acq_rel);
    const auto action = policy_.on_error(now_us(), fatal);
    if (action == RecoveryPolicy::Action::Recreate) {
        MAYA_LOGW("decoder: recreating codec");
        destroy_codec();
        reset_inputs();
        codec_ = build_codec();
        if (!codec_)
            MAYA_LOGE("decoder: recreate failed, will retry");
    } else {
        // Async mode: flush leaves the codec stopped-ish; start() is required to resume.
        if (AMediaCodec_flush(codec_) != AMEDIA_OK || AMediaCodec_start(codec_) != AMEDIA_OK) {
            MAYA_LOGW("decoder: flush/start failed, escalating to recreate");
            destroy_codec();
            codec_ = build_codec();
        }
        reset_inputs();
    }
    recoveries.fetch_add(1, std::memory_order_relaxed);
    if (codec_ && policy_.should_request_idr(now_us()))
        events_.on_decoder_idr_needed(MAYA_IDR_REASON_DECODER_ERROR);
}

void Decoder::pump_input() {
    for (;;) {
        if (held_idx_ < 0 && !free_in_.try_pop(held_idx_)) {
            held_idx_ = -1;
            return;
        }
        AuSlot *s = nullptr;
        if (!queue_.try_pop(s))
            return; // keep held_idx_ for the next AU
        if (!policy_.allow_au((s->flags & MAYA_FLAG_KEYFRAME) != 0)) {
            drop_slot(s); // undecodable until the next keyframe
            continue;
        }
        size_t cap = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(held_idx_), &cap);
        if (!buf || s->size > cap) {
            MAYA_LOGW("decoder: AU %u (%u bytes) does not fit input buffer (%zu)", s->seq, s->size,
                      cap);
            drop_slot(s);
            held_idx_ = -1; // index may be stale; wait for a fresh one
            error_pending_.store(true, std::memory_order_release);
            return;
        }
        std::memcpy(buf, s->data, s->size);
        auto &tr = stats_.trace[s->seq & 63];
        tr.t_recv.store(s->t_recv_us, std::memory_order_release);
        tr.t_decoded.store(0, std::memory_order_relaxed);
        const media_status_t st = AMediaCodec_queueInputBuffer(
            codec_, static_cast<size_t>(held_idx_), 0, s->size, s->seq, 0);
        held_idx_ = -1;
        pool_.release(s); // the decoder worker is the only releaser
        if (st != AMEDIA_OK) {
            MAYA_LOGW("decoder: queueInputBuffer failed: %d", static_cast<int>(st));
            error_pending_.store(true, std::memory_order_release);
            return;
        }
    }
}

} // namespace maya::client
