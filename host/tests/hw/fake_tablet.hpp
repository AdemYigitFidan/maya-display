#pragma once
// In-test fake tablet for the Session hw tests (and reusable by later tasks): two loopback TCP
// connections (video + control), HELLO/REQUEST_IDR/BYE senders, and message readers built on
// proto::StreamReassembler. PINGs on the control channel are answered with PONGs automatically
// so that the host's clock sync works.
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

#include "clock.hpp"
#include "maya_proto.h"
#include "maya_proto_codec.hpp"
#include "result.hpp"
#include "sock.hpp"
#include "unique_fd.hpp"

namespace maya::hw {

struct TabletMsg {
    uint8_t type = 0;
    uint32_t seq = 0;
    uint64_t t_capture_us = 0;
    uint32_t flags = 0;
    std::vector<uint8_t> payload;

    template <class T> bool as(T &out) const { return proto::read_payload<T>(payload, out); }
};

class FakeTablet {
  public:
    static Result<std::unique_ptr<FakeTablet>> connect(uint16_t video_port, uint16_t control_port,
                                                       int timeout_ms = 3000) {
        auto v = tools::connect_tcp(video_port, timeout_ms);
        if (!v.ok())
            return v.error();
        auto c = tools::connect_tcp(control_port, timeout_ms);
        if (!c.ok())
            return c.error();
        std::unique_ptr<FakeTablet> t(new FakeTablet());
        t->video_ = std::make_unique<Stream>(std::move(v).value(), 4u << 20);
        t->control_ = std::make_unique<Stream>(std::move(c).value(), 1u << 20);
        tools::set_nodelay(t->control_->fd.get());
        return t;
    }

    static MayaHello make_hello(uint16_t proto_version = MAYA_PROTO_VERSION, uint16_t max_w = 4096,
                                uint16_t max_h = 4096) {
        MayaHello h{};
        h.proto_version = proto_version;
        h.android_api = 34;
        h.panel_w = 2944;
        h.panel_h = 1840;
        h.panel_ppi_x10 = 2730;
        h.n_refresh = 2;
        h.refresh_rates_x100[0] = 6000;
        h.refresh_rates_x100[1] = 14400;
        h.n_codecs = 1;
        h.codecs[0] = {MAYA_FOURCC_HEVC, max_w, max_h, MAYA_CAP_LOW_LATENCY};
        std::strncpy(h.decoder_name, "c2.fake.hevc", sizeof h.decoder_name - 1);
        return h;
    }

    bool send_hello(const MayaHello &h) { return send(MAYA_MSG_HELLO, h); }
    bool send_request_idr(uint32_t reason) {
        return send(MAYA_MSG_REQUEST_IDR, MayaRequestIdr{reason});
    }
    bool send_bye(uint32_t reason) { return send(MAYA_MSG_BYE, MayaBye{reason}); }

    // Next control-channel message (PINGs are consumed and answered). nullopt on timeout/EOF.
    std::optional<TabletMsg> next_control(int timeout_ms) {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms) * 1000u;
        for (;;) {
            const int left = remaining_ms(deadline);
            auto m = read_msg(*control_, left);
            if (!m)
                return std::nullopt;
            if (m->type == MAYA_MSG_PING) {
                ++pings_;
                MayaPing p{};
                m->as(p);
                const uint64_t now = now_us();
                const MayaPong pong{p.t0_host_us, now, now};
                (void)send(MAYA_MSG_PONG, pong);
                continue;
            }
            return m;
        }
    }

    // Reads control messages until one of `type` arrives (others are discarded).
    std::optional<TabletMsg> wait_control(uint8_t type, int timeout_ms) {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms) * 1000u;
        for (;;) {
            auto m = next_control(remaining_ms(deadline));
            if (!m || m->type == type)
                return m;
        }
    }

    std::optional<TabletMsg> next_video(int timeout_ms) { return read_msg(*video_, timeout_ms); }

    // True once the control socket hit EOF/error (messages arriving meanwhile are discarded).
    bool wait_control_closed(int timeout_ms) {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms) * 1000u;
        while (!control_->eof) {
            if (remaining_ms(deadline) == 0)
                return false;
            (void)next_control(remaining_ms(deadline));
        }
        return true;
    }

    void close() {
        video_.reset();
        control_.reset();
    }
    uint32_t pings() const { return pings_; }

  private:
    struct Stream {
        UniqueFd fd;
        std::vector<uint8_t> scratch;
        proto::StreamReassembler re;
        bool eof = false;
        Stream(UniqueFd f, size_t scratch_bytes)
            : fd(std::move(f)), scratch(scratch_bytes), re(scratch) {}
    };
    FakeTablet() = default;

    static int remaining_ms(uint64_t deadline_us) {
        const uint64_t now = now_us();
        return now >= deadline_us ? 0 : static_cast<int>((deadline_us - now + 999) / 1000);
    }

    template <class T> bool send(uint8_t type, const T &v) {
        if (!control_)
            return false;
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        return tools::send_msg(control_->fd.get(), type, ++out_seq_, now_us(), 0,
                               std::span<const uint8_t>(p, sizeof v))
            .ok();
    }

    static std::optional<TabletMsg> read_msg(Stream &s, int timeout_ms) {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms) * 1000u;
        for (;;) {
            proto::MessageView mv;
            if (s.re.next(mv)) {
                TabletMsg m;
                m.type = mv.hdr.type;
                m.seq = mv.hdr.seq;
                m.t_capture_us = mv.hdr.t_capture_us;
                m.flags = mv.hdr.flags;
                m.payload.assign(mv.payload.begin(), mv.payload.end());
                return m;
            }
            if (s.eof || s.re.error() != proto::ProtoError::None)
                return std::nullopt;
            const int left = remaining_ms(deadline);
            pollfd p{s.fd.get(), POLLIN, 0};
            const int pr = ::poll(&p, 1, left);
            if (pr == 0)
                return std::nullopt;
            if (pr < 0)
                continue;
            auto area = s.re.write_area();
            if (area.empty())
                return std::nullopt;
            const ssize_t n = ::recv(s.fd.get(), area.data(), area.size(), MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                s.eof = true;
                continue; // deliver what is already buffered first
            }
            if (n > 0)
                s.re.commit(static_cast<size_t>(n));
        }
    }

    std::unique_ptr<Stream> video_, control_;
    uint32_t out_seq_ = 0;
    uint32_t pings_ = 0;
};

} // namespace maya::hw
