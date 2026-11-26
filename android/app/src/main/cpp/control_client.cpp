#include "control_client.hpp"

#include <array>
#include <utility>

#include "log.hpp"

namespace maya::client {

ControlClient::ControlClient(ControlTx &tx, Stats &stats, ConfigListener &cfg, CursorSink &cursor,
                             std::string caps_json, uint64_t (*clock)())
    : tx_(tx), stats_(stats), cfg_(cfg), cursor_(cursor), caps_json_(std::move(caps_json)),
      clock_(clock) {}

void ControlClient::set_display_mode(uint16_t w, uint16_t h, uint16_t hz) noexcept {
    mode_w_.store(w, std::memory_order_relaxed);
    mode_h_.store(h, std::memory_order_relaxed);
    mode_hz_.store(hz, std::memory_order_relaxed);
}

void ControlClient::on_connected() {
    last_stats_us_ = clock_();
    has_base_ = true;
    HelloCaps caps;
    if (!parse_hello_caps(caps_json_, caps)) {
        MAYA_LOGE("HELLO caps JSON invalid; sending BYE(INTERNAL)");
        send_bye(MAYA_BYE_REASON_INTERNAL);
        return;
    }
    MayaHello hello = build_hello(caps);
    std::array<uint8_t, sizeof(MayaHello)> buf;
    proto::write_payload(hello, buf);
    tx_.send(MAYA_MSG_HELLO, buf);
}

void ControlClient::on_control_message(const proto::MessageView &msg) {
    switch (msg.hdr.type) {
    case MAYA_MSG_PING: {
        uint64_t t1 = clock_();
        MayaPing ping;
        if (!proto::read_payload(msg.payload, ping))
            return;
        MayaPong pong = make_pong(ping, t1, 0);
        pong.t2_client_tx_us = clock_();
        std::array<uint8_t, sizeof(MayaPong)> buf;
        proto::write_payload(pong, buf);
        tx_.send(MAYA_MSG_PONG, buf);
        break;
    }
    case MAYA_MSG_CONFIG: {
        MayaConfig cfg;
        if (!proto::read_payload(msg.payload, cfg)) {
            MAYA_LOGE("short CONFIG (%zu bytes)", msg.payload.size());
            send_bye(MAYA_BYE_REASON_INTERNAL);
            return;
        }
        cfg_.on_config(cfg);
        break;
    }
    case MAYA_MSG_CURSOR_SHAPE: {
        if (!validate_cursor_shape(msg.payload)) {
            MAYA_LOGW("malformed CURSOR_SHAPE ignored (%zu bytes)", msg.payload.size());
            return;
        }
        MayaCursorShape shape;
        proto::read_payload(msg.payload, shape);
        cursor_.on_cursor_shape(shape, msg.payload.subspan(sizeof(MayaCursorShape)));
        break;
    }
    case MAYA_MSG_CURSOR_POS: {
        MayaCursorPos pos;
        if (proto::read_payload(msg.payload, pos))
            cursor_.on_cursor_pos(pos);
        break;
    }
    case MAYA_MSG_BYE: {
        MayaBye bye{};
        proto::read_payload(msg.payload, bye);
        MAYA_LOGI("host BYE reason=%u", bye.reason);
        break;
    }
    default:
        break;
    }
}

void ControlClient::on_tick(uint64_t now) {
    if (!has_base_) { // tolerate a tick without a preceding on_connected
        last_stats_us_ = now;
        has_base_ = true;
        return;
    }
    if (now < last_stats_us_ || now - last_stats_us_ < 1000000)
        return;
    send_stats(now);
}

void ControlClient::send_stats(uint64_t now) {
    uint32_t interval_ms = static_cast<uint32_t>((now - last_stats_us_) / 1000);
    last_stats_us_ = now;
    MayaStats st;
    stats_.snapshot(st, interval_ms);
    std::array<uint8_t, sizeof(MayaStats)> buf;
    proto::write_payload(st, buf);
    tx_.send(MAYA_MSG_STATS, buf);
    MAYA_LOGI("STATS recv=%u dec=%u rend=%u drop=%u decode_us p50/p95=%u/%u render_us p50/p95=%u/%u "
              "recv_swap_us p95=%u mode=%ux%u@%u",
              st.frames_recv, st.frames_decoded, st.frames_rendered, st.frames_dropped,
              st.decode_us_p50, st.decode_us_p95, st.render_us_p50, st.render_us_p95,
              stats_.recv_swap_us.p95(), mode_w_.load(std::memory_order_relaxed),
              mode_h_.load(std::memory_order_relaxed), mode_hz_.load(std::memory_order_relaxed));
}

void ControlClient::on_disconnected() { has_base_ = false; }

void ControlClient::request_idr(uint32_t reason) {
    MayaRequestIdr r{reason};
    std::array<uint8_t, sizeof(MayaRequestIdr)> buf;
    proto::write_payload(r, buf);
    tx_.send(MAYA_MSG_REQUEST_IDR, buf);
}

void ControlClient::send_bye(uint32_t reason) {
    MayaBye b{reason};
    std::array<uint8_t, sizeof(MayaBye)> buf;
    proto::write_payload(b, buf);
    tx_.send(MAYA_MSG_BYE, buf);
}

} // namespace maya::client
