// maya-testrecv: fake tablet. Connects to a host (maya-testsend), does HELLO/CONFIG, receives
// VIDEO_AUs, validates sequence continuity and writes the payloads to a file.
#include <getopt.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "clock.hpp"
#include "log.hpp"
#include "maya_proto_codec.hpp"
#include "sock.hpp"

using namespace maya;
using namespace maya::tools;

namespace {

constexpr const char *kMod = "testrecv";

std::atomic<bool> g_stop{false};
std::atomic<int> g_sigint_count{0};

void on_sigint(int) {
    if (g_sigint_count.fetch_add(1) >= 1)
        _exit(130);
    g_stop.store(true);
}

struct Options {
    std::string out;
    uint64_t throttle_bps = 0; // 0: unlimited
    uint16_t video_port = MAYA_PORT_VIDEO;
    uint16_t control_port = MAYA_PORT_CONTROL;
    int connect_timeout_ms = 10000;
    int64_t expect_frames = -1;
    int rcvbuf = 0;      // SO_RCVBUF for the video socket (0: kernel default)
    std::string lat_csv; // per-AU "seq,t_recv_us,latency_us" (empty: off)
};

void usage(FILE *f) {
    std::fprintf(f, "usage: maya-testrecv --out F [--throttle-bps N] [--video-port P]\n"
                    "                     [--control-port P] [--connect-timeout-ms 10000]\n"
                    "                     [--expect-frames N] [--rcvbuf BYTES] [--lat-csv FILE]\n"
                    "--throttle-bps N: limit the video read rate to N bytes per second.\n"
                    "--rcvbuf BYTES:   SO_RCVBUF of the video socket, set before connect().\n"
                    "--lat-csv FILE:   write seq,t_recv_us,latency_us for every received AU.\n"
                    "Exit: 0 ok, 1 error, 2 usage, 3 --expect-frames mismatch.\n");
}

bool parse_uint(const char *s, uint64_t max, uint64_t &out) {
    char *end = nullptr;
    errno = 0;
    unsigned long long v = std::strtoull(s, &end, 10);
    if (errno || end == s || *end != '\0' || v > max || s[0] == '-')
        return false;
    out = v;
    return true;
}

// 0 ok, 2 usage error, 3 help.
int parse_args(int argc, char **argv, Options &o) {
    enum { kOut = 256, kThrottle, kVPort, kCPort, kTimeout, kExpect, kRcvbuf, kLatCsv, kHelp };
    static const option longopts[] = {{"out", 1, nullptr, kOut},
                                      {"throttle-bps", 1, nullptr, kThrottle},
                                      {"video-port", 1, nullptr, kVPort},
                                      {"control-port", 1, nullptr, kCPort},
                                      {"connect-timeout-ms", 1, nullptr, kTimeout},
                                      {"expect-frames", 1, nullptr, kExpect},
                                      {"rcvbuf", 1, nullptr, kRcvbuf},
                                      {"lat-csv", 1, nullptr, kLatCsv},
                                      {"help", 0, nullptr, kHelp},
                                      {nullptr, 0, nullptr, 0}};
    int c;
    uint64_t v;
    while ((c = getopt_long(argc, argv, "", longopts, nullptr)) != -1) {
        switch (c) {
        case kOut:
            o.out = optarg;
            break;
        case kThrottle:
            if (!parse_uint(optarg, UINT64_MAX, v)) {
                std::fprintf(stderr, "maya-testrecv: bad --throttle-bps '%s'\n", optarg);
                return 2;
            }
            o.throttle_bps = v;
            break;
        case kVPort:
        case kCPort:
            if (!parse_uint(optarg, 65535, v) || v == 0) {
                std::fprintf(stderr, "maya-testrecv: bad port '%s'\n", optarg);
                return 2;
            }
            (c == kVPort ? o.video_port : o.control_port) = static_cast<uint16_t>(v);
            break;
        case kTimeout:
            if (!parse_uint(optarg, 3600000, v)) {
                std::fprintf(stderr, "maya-testrecv: bad --connect-timeout-ms '%s'\n", optarg);
                return 2;
            }
            o.connect_timeout_ms = static_cast<int>(v);
            break;
        case kExpect:
            if (!parse_uint(optarg, INT64_MAX, v)) {
                std::fprintf(stderr, "maya-testrecv: bad --expect-frames '%s'\n", optarg);
                return 2;
            }
            o.expect_frames = static_cast<int64_t>(v);
            break;
        case kRcvbuf:
            if (!parse_uint(optarg, 1u << 30, v) || v == 0) {
                std::fprintf(stderr, "maya-testrecv: bad --rcvbuf '%s'\n", optarg);
                return 2;
            }
            o.rcvbuf = static_cast<int>(v);
            break;
        case kLatCsv:
            o.lat_csv = optarg;
            break;
        case kHelp:
            usage(stdout);
            return 3;
        default:
            usage(stderr);
            return 2;
        }
    }
    if (optind != argc || o.out.empty()) {
        usage(stderr);
        return 2;
    }
    return 0;
}

void set_rcv_timeout(int fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

struct Shared {
    std::atomic<bool> stop_control{false};
    std::atomic<bool> control_closed{false};
    std::atomic<bool> peer_bye{false};
    std::atomic<uint64_t> pings{0};
    std::mutex mu;
    std::deque<MayaFrameSample> samples; // recent frames, guarded by mu
    uint32_t frames_since_stats = 0;     // guarded by mu
};

void control_loop(int cfd, proto::StreamReassembler &re, uint32_t next_seq, Shared &sh) {
    set_rcv_timeout(cfd, 100);
    uint64_t next_stats = now_us() + 1000000;
    auto send_ctl = [&](uint8_t type, const auto &payload) {
        std::array<uint8_t, sizeof payload> buf;
        proto::write_payload(payload, buf);
        return send_msg(cfd, type, next_seq++, now_us(), 0, buf, 65536, &g_stop).ok();
    };
    bool alive = true;
    while (alive && !sh.stop_control.load()) {
        proto::MessageView m;
        while (alive && re.next(m)) {
            switch (m.hdr.type) {
            case MAYA_MSG_PING: {
                const uint64_t t1 = now_us();
                MayaPing p;
                if (!proto::read_payload(m.payload, p))
                    break;
                MayaPong pong{};
                pong.t0_host_us = p.t0_host_us;
                pong.t1_client_rx_us = t1;
                pong.t2_client_tx_us = now_us();
                ++sh.pings;
                if (!send_ctl(MAYA_MSG_PONG, pong))
                    alive = false;
                break;
            }
            case MAYA_MSG_CONFIG:
                MAYA_LOG(LogLevel::Info, kMod, "CONFIG update received");
                break;
            case MAYA_MSG_BYE: {
                MayaBye b{};
                (void)proto::read_payload(m.payload, b);
                MAYA_LOG(LogLevel::Info, kMod, "BYE reason=%u", b.reason);
                sh.peer_bye.store(true);
                alive = false;
                break;
            }
            default:
                MAYA_LOG(LogLevel::Debug, kMod, "ignoring control message 0x%02x", m.hdr.type);
            }
        }
        if (!alive)
            break;
        if (re.error() != proto::ProtoError::None) {
            MAYA_LOG(LogLevel::Error, kMod, "control stream error %d",
                     static_cast<int>(re.error()));
            break;
        }
        if (now_us() >= next_stats) {
            MayaStats s{};
            s.interval_ms = 1000;
            {
                std::lock_guard lk(sh.mu);
                s.frames_recv = sh.frames_since_stats;
                sh.frames_since_stats = 0;
                const std::size_t n =
                    std::min<std::size_t>(sh.samples.size(), MAYA_MAX_FRAME_SAMPLES);
                for (std::size_t i = 0; i < n; ++i)
                    s.samples[i] = sh.samples[sh.samples.size() - n + i];
                s.n_samples = static_cast<uint32_t>(n);
                sh.samples.clear();
            }
            if (!send_ctl(MAYA_MSG_STATS, s))
                break;
            next_stats += 1000000;
        }
        auto area = re.write_area();
        ssize_t n = ::recv(cfd, area.data(), area.size(), 0);
        if (n > 0) {
            re.commit(static_cast<std::size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            MAYA_LOG(LogLevel::Error, kMod, "control recv: %s", std::strerror(errno));
            break;
        }
    }
    sh.control_closed.store(true);
}

int64_t percentile(std::vector<uint64_t> v, double p) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return static_cast<int64_t>(v[static_cast<std::size_t>(p * static_cast<double>(v.size() - 1))]);
}

} // namespace

int main(int argc, char **argv) {
    Options o;
    if (int rc = parse_args(argc, argv, o); rc != 0)
        return rc == 3 ? 0 : rc;

    struct sigaction sa {};
    sa.sa_handler = on_sigint;
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::signal(SIGPIPE, SIG_IGN);

    FILE *out = std::fopen(o.out.c_str(), "wb");
    if (!out) {
        std::fprintf(stderr, "maya-testrecv: cannot open '%s': %s\n", o.out.c_str(),
                     std::strerror(errno));
        return 1;
    }

    // Video first, then control (protocol order).
    auto vfd = connect_tcp(o.video_port, o.connect_timeout_ms, o.rcvbuf);
    if (!vfd.ok()) {
        std::fprintf(stderr, "maya-testrecv: video connect: %s\n", vfd.error().message.c_str());
        return 1;
    }
    auto cfd = connect_tcp(o.control_port, o.connect_timeout_ms);
    if (!cfd.ok()) {
        std::fprintf(stderr, "maya-testrecv: control connect: %s\n", cfd.error().message.c_str());
        return 1;
    }
    const int vsock = vfd.value().get();
    const int csock = cfd.value().get();
    set_nodelay(csock);

    uint32_t ctl_seq = 0;
    {
        MayaHello h{};
        h.proto_version = MAYA_PROTO_VERSION;
        h.android_api = 34;
        h.panel_w = 2944;
        h.panel_h = 1840;
        h.panel_ppi_x10 = 2730;
        h.n_refresh = 2;
        h.n_codecs = 1;
        h.refresh_rates_x100[0] = 6000;
        h.refresh_rates_x100[1] = 12000;
        h.codecs[0] =
            MayaCodecCap{MAYA_FOURCC_HEVC, 2944, 1840, MAYA_CAP_NATIVE60 | MAYA_CAP_LOW_LATENCY};
        std::strncpy(h.decoder_name, "maya-testrecv", MAYA_DECODER_NAME_LEN - 1);
        std::array<uint8_t, sizeof h> buf;
        proto::write_payload(h, buf);
        auto r = send_msg(csock, MAYA_MSG_HELLO, ctl_seq++, now_us(), 0, buf, 65536, &g_stop);
        if (!r.ok()) {
            std::fprintf(stderr, "maya-testrecv: HELLO send failed: %s\n",
                         r.error().message.c_str());
            return 1;
        }
    }

    // Wait for CONFIG synchronously.
    std::vector<uint8_t> cscratch(1u << 20);
    proto::StreamReassembler cre{std::span<uint8_t>(cscratch)};
    set_rcv_timeout(csock, 100);
    {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(o.connect_timeout_ms) * 1000u;
        bool got = false;
        while (!got && !g_stop.load()) {
            proto::MessageView m;
            while (cre.next(m)) {
                if (m.hdr.type == MAYA_MSG_CONFIG) {
                    MayaConfig c;
                    if (!proto::read_payload(m.payload, c)) {
                        std::fprintf(stderr,
                                     "maya-testrecv: short CONFIG payload (%zu < %zu bytes)\n",
                                     m.payload.size(), sizeof(MayaConfig));
                        MayaBye b{};
                        b.reason = MAYA_BYE_REASON_INTERNAL;
                        std::array<uint8_t, sizeof b> bb;
                        proto::write_payload(b, bb);
                        (void)send_msg(csock, MAYA_MSG_BYE, ctl_seq++, now_us(), 0, bb, 65536,
                                       &g_stop);
                        return 1;
                    }
                    {
                        MAYA_LOG(LogLevel::Info, kMod,
                                 "CONFIG session=%u codec=0x%08x enc=%ux%u range=%u link=%u",
                                 c.session_id, c.codec_fourcc, c.enc_w, c.enc_h, c.color_range,
                                 c.link_class);
                        got = true;
                        break;
                    }
                } else if (m.hdr.type == MAYA_MSG_BYE) {
                    std::fprintf(stderr, "maya-testrecv: host sent BYE before CONFIG\n");
                    return 1;
                }
            }
            if (got)
                break;
            if (cre.error() != proto::ProtoError::None || now_us() >= deadline) {
                std::fprintf(stderr, "maya-testrecv: no CONFIG (%s)\n",
                             cre.error() != proto::ProtoError::None ? "stream error" : "timeout");
                return 1;
            }
            auto area = cre.write_area();
            ssize_t n = ::recv(csock, area.data(), area.size(), 0);
            if (n > 0) {
                cre.commit(static_cast<std::size_t>(n));
            } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                std::fprintf(stderr, "maya-testrecv: control closed before CONFIG\n");
                return 1;
            }
        }
        if (!got)
            return 1;
    }

    Shared sh;
    std::thread ctl(control_loop, csock, std::ref(cre), ctl_seq, std::ref(sh));

    // Video receive loop.
    std::vector<uint8_t> scratch(4u << 20);
    proto::StreamReassembler re{std::span<uint8_t>(scratch)};
    set_rcv_timeout(vsock, 100);
    uint64_t frames = 0, bytes = 0, gaps = 0;
    uint32_t expect_seq = 0;
    std::vector<uint64_t> lat;
    lat.reserve(4096);
    struct LatRow {
        uint32_t seq;
        uint64_t t_recv_us;
        int64_t latency_us;
    };
    std::vector<LatRow> lat_rows; // only filled with --lat-csv
    if (!o.lat_csv.empty())
        lat_rows.reserve(65536);
    bool error = false;
    // Token bucket (bytes). Burst = 1/20 s worth, at least one read quantum.
    constexpr std::size_t kThrottleQuantum = 16384;
    double tokens = 0;
    uint64_t last_refill = now_us();
    const double burst =
        std::max(static_cast<double>(o.throttle_bps) / 20.0, static_cast<double>(kThrottleQuantum));

    while (!g_stop.load()) {
        auto area = re.write_area();
        if (area.empty()) {
            std::fprintf(stderr, "maya-testrecv: video stream error %d\n",
                         static_cast<int>(re.error()));
            error = true;
            break;
        }
        std::size_t want = area.size();
        if (o.throttle_bps != 0) {
            want = std::min(want, kThrottleQuantum);
            for (;;) {
                const uint64_t now = now_us();
                tokens = std::min(burst, tokens + static_cast<double>(now - last_refill) / 1e6 *
                                                      static_cast<double>(o.throttle_bps));
                last_refill = now;
                if (tokens >= 1.0 || g_stop.load())
                    break;
                ::usleep(1000);
            }
            want = std::min(want, static_cast<std::size_t>(tokens));
            if (want == 0)
                continue;
        }
        ssize_t n = ::recv(vsock, area.data(), want, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                continue;
            std::fprintf(stderr, "maya-testrecv: video recv: %s\n", std::strerror(errno));
            error = true;
            break;
        }
        if (n == 0)
            break; // EOF
        tokens -= static_cast<double>(n);
        re.commit(static_cast<std::size_t>(n));
        const uint64_t t_recv = now_us();
        proto::MessageView m;
        while (re.next(m)) {
            if (m.hdr.type != MAYA_MSG_VIDEO_AU) {
                MAYA_LOG(LogLevel::Warn, kMod, "unexpected type 0x%02x on video socket",
                         m.hdr.type);
                continue;
            }
            if (m.hdr.seq != expect_seq) {
                const uint32_t gap = m.hdr.seq - expect_seq;
                gaps += gap;
                MAYA_LOG(LogLevel::Error, kMod, "seq gap: expected %u got %u", expect_seq,
                         m.hdr.seq);
            }
            expect_seq = m.hdr.seq + 1;
            if (!m.payload.empty() &&
                std::fwrite(m.payload.data(), 1, m.payload.size(), out) != m.payload.size()) {
                std::fprintf(stderr, "maya-testrecv: write to '%s' failed\n", o.out.c_str());
                error = true;
            }
            ++frames;
            bytes += m.payload.size();
            lat.push_back(t_recv - m.hdr.t_capture_us);
            if (!o.lat_csv.empty())
                lat_rows.push_back(
                    {m.hdr.seq, t_recv,
                     static_cast<int64_t>(t_recv) - static_cast<int64_t>(m.hdr.t_capture_us)});
            MayaFrameSample fs{};
            fs.seq = m.hdr.seq;
            fs.t_recv_us = t_recv;
            // testrecv has no decoder or renderer: decode/swap times equal the receive time so the
            // stats CSV is populated with meaningful (zero-decode) latencies.
            fs.t_decoded_us = fs.t_swap_us = t_recv;
            std::lock_guard lk(sh.mu);
            sh.samples.push_back(fs);
            if (sh.samples.size() > MAYA_MAX_FRAME_SAMPLES)
                sh.samples.pop_front();
            ++sh.frames_since_stats;
        }
        if (error)
            break;
        if (re.error() != proto::ProtoError::None) {
            std::fprintf(stderr, "maya-testrecv: video stream error %d\n",
                         static_cast<int>(re.error()));
            error = true;
            break;
        }
    }
    const bool truncated = re.buffered() != 0;
    if (truncated) {
        std::fprintf(stderr, "maya-testrecv: stream ended mid-message (%zu bytes buffered)\n",
                     re.buffered());
    }

    // Give the control channel a moment to deliver BYE / EOF, then stop it.
    for (int i = 0; i < 100 && !sh.control_closed.load() && !g_stop.load(); ++i)
        ::usleep(10000);
    sh.stop_control.store(true);
    ctl.join();
    if (std::fclose(out) != 0) {
        std::fprintf(stderr, "maya-testrecv: close '%s' failed\n", o.out.c_str());
        error = true;
    }

    if (!o.lat_csv.empty()) {
        FILE *lf = std::fopen(o.lat_csv.c_str(), "w");
        if (!lf) {
            std::fprintf(stderr, "maya-testrecv: cannot open '%s': %s\n", o.lat_csv.c_str(),
                         std::strerror(errno));
            error = true;
        } else {
            std::fputs("seq,t_recv_us,latency_us\n", lf);
            for (const auto &r : lat_rows)
                std::fprintf(lf, "%u,%" PRIu64 ",%" PRId64 "\n", r.seq, r.t_recv_us, r.latency_us);
            if (std::fclose(lf) != 0) {
                std::fprintf(stderr, "maya-testrecv: write '%s' failed\n", o.lat_csv.c_str());
                error = true;
            }
        }
    }

    std::printf("testrecv: frames=%" PRIu64 " bytes=%" PRIu64 " seq_gaps=%" PRIu64
                " skipped_unknown=%" PRIu64 " pings=%" PRIu64 " latency_us_p50=%" PRId64
                " latency_us_p99=%" PRId64 " bye=%d\n",
                frames, bytes, gaps, re.skipped_unknown(), sh.pings.load(), percentile(lat, 0.5),
                percentile(lat, 0.99), sh.peer_bye.load() ? 1 : 0);
    std::fflush(stdout);

    if (error || truncated || gaps != 0 || (!sh.peer_bye.load() && !g_stop.load()))
        return 1;
    if (o.expect_frames >= 0 && frames != static_cast<uint64_t>(o.expect_frames)) {
        std::fprintf(stderr, "maya-testrecv: expected %" PRId64 " frames, got %" PRIu64 "\n",
                     o.expect_frames, frames);
        return 3;
    }
    return 0;
}
