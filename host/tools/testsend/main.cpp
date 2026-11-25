// maya-testsend: plays an Annex-B HEVC file as the host side of maya-proto (no encoder needed).
// Listens on both loopback ports, waits for HELLO, sends CONFIG and paces VIDEO_AUs.
#include <getopt.h>
#include <signal.h>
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
#include <fstream>
#include <iterator>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>

#include "annexb.hpp"
#include "clock.hpp"
#include "corrupt.hpp"
#include "log.hpp"
#include "maya_proto_codec.hpp"
#include "sock.hpp"

using namespace maya;
using namespace maya::tools;

namespace {

constexpr const char *kMod = "testsend";

std::atomic<bool> g_stop{false};
std::atomic<int> g_sigint_count{0};

void on_sigint(int) {
    if (g_sigint_count.fetch_add(1) >= 1)
        _exit(130);
    g_stop.store(true);
}

struct Options {
    std::string file;
    uint16_t w = 0, h = 0;
    double fps = 60.0;
    int64_t frames = -1; // <0: all
    bool loop = false;
    uint16_t video_port = MAYA_PORT_VIDEO;
    uint16_t control_port = MAYA_PORT_CONTROL;
    std::size_t chunk = 65536;
    int accept_timeout_ms = 10000;
    uint64_t corrupt_every = 0; // 0: off
    CorruptKind corrupt_kind = CorruptKind::Slice;
    uint8_t color_range = 1; // CONFIG color_range: 0 limited, 1 full
};

void usage(FILE *f) {
    std::fprintf(f,
                 "usage: maya-testsend --file F [--size WxH] [--fps 60] [--frames N] [--loop]\n"
                 "                     [--video-port P] [--control-port P] [--chunk 65536]\n"
                 "                     [--accept-timeout-ms 10000] [--color-range 0|1]\n"
                 "                     [--corrupt-every N] [--corrupt-kind slice|truncate]\n"
                 "Without --size the WxH is taken from the file name (e.g. clip_1472x920.hevc).\n"
                 "Exit: 0 success, 1 error, 2 usage.\n");
}

bool parse_size(const std::string &s, uint16_t &w, uint16_t &h) {
    unsigned a = 0, b = 0;
    char x = 0;
    int consumed = 0;
    if (std::sscanf(s.c_str(), "%u%c%u%n", &a, &x, &b, &consumed) != 3 || (x != 'x' && x != 'X') ||
        static_cast<std::size_t>(consumed) != s.size() || a == 0 || b == 0 || a > 65535 ||
        b > 65535)
        return false;
    w = static_cast<uint16_t>(a);
    h = static_cast<uint16_t>(b);
    return true;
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

// 0 ok, 2 usage error (message already printed), 3 help requested.
int parse_args(int argc, char **argv, Options &o) {
    enum {
        kFile = 256,
        kSize,
        kFps,
        kFrames,
        kLoop,
        kVPort,
        kCPort,
        kChunk,
        kAccept,
        kCorruptEvery,
        kCorruptKind,
        kColorRange,
        kHelp
    };
    static const option longopts[] = {{"file", 1, nullptr, kFile},
                                      {"size", 1, nullptr, kSize},
                                      {"fps", 1, nullptr, kFps},
                                      {"frames", 1, nullptr, kFrames},
                                      {"loop", 0, nullptr, kLoop},
                                      {"video-port", 1, nullptr, kVPort},
                                      {"control-port", 1, nullptr, kCPort},
                                      {"chunk", 1, nullptr, kChunk},
                                      {"accept-timeout-ms", 1, nullptr, kAccept},
                                      {"corrupt-every", 1, nullptr, kCorruptEvery},
                                      {"corrupt-kind", 1, nullptr, kCorruptKind},
                                      {"color-range", 1, nullptr, kColorRange},
                                      {"help", 0, nullptr, kHelp},
                                      {nullptr, 0, nullptr, 0}};
    std::string size_arg;
    int c;
    uint64_t v;
    while ((c = getopt_long(argc, argv, "", longopts, nullptr)) != -1) {
        switch (c) {
        case kFile:
            o.file = optarg;
            break;
        case kSize:
            size_arg = optarg;
            break;
        case kFps: {
            char *end = nullptr;
            o.fps = std::strtod(optarg, &end);
            if (*end != '\0' || !(o.fps > 0.0) || o.fps > 100000.0) {
                std::fprintf(stderr, "maya-testsend: bad --fps '%s'\n", optarg);
                return 2;
            }
            break;
        }
        case kFrames:
            if (!parse_uint(optarg, INT64_MAX, v)) {
                std::fprintf(stderr, "maya-testsend: bad --frames '%s'\n", optarg);
                return 2;
            }
            o.frames = static_cast<int64_t>(v);
            break;
        case kLoop:
            o.loop = true;
            break;
        case kVPort:
        case kCPort:
            if (!parse_uint(optarg, 65535, v) || v == 0) {
                std::fprintf(stderr, "maya-testsend: bad port '%s'\n", optarg);
                return 2;
            }
            (c == kVPort ? o.video_port : o.control_port) = static_cast<uint16_t>(v);
            break;
        case kChunk:
            if (!parse_uint(optarg, 1u << 24, v) || v == 0) {
                std::fprintf(stderr, "maya-testsend: bad --chunk '%s'\n", optarg);
                return 2;
            }
            o.chunk = static_cast<std::size_t>(v);
            break;
        case kAccept:
            if (!parse_uint(optarg, 3600000, v)) {
                std::fprintf(stderr, "maya-testsend: bad --accept-timeout-ms '%s'\n", optarg);
                return 2;
            }
            o.accept_timeout_ms = static_cast<int>(v);
            break;
        case kCorruptEvery:
            if (!parse_uint(optarg, INT64_MAX, v) || v == 0) {
                std::fprintf(stderr, "maya-testsend: bad --corrupt-every '%s' (want N >= 1)\n",
                             optarg);
                return 2;
            }
            o.corrupt_every = v;
            break;
        case kCorruptKind:
            if (std::strcmp(optarg, "slice") == 0) {
                o.corrupt_kind = CorruptKind::Slice;
            } else if (std::strcmp(optarg, "truncate") == 0) {
                o.corrupt_kind = CorruptKind::Truncate;
            } else {
                std::fprintf(stderr, "maya-testsend: bad --corrupt-kind '%s'\n", optarg);
                return 2;
            }
            break;
        case kColorRange:
            if (!parse_uint(optarg, 1, v)) {
                std::fprintf(stderr, "maya-testsend: bad --color-range '%s' (want 0 or 1)\n",
                             optarg);
                return 2;
            }
            o.color_range = static_cast<uint8_t>(v);
            break;
        case kHelp:
            usage(stdout);
            return 3;
        default:
            usage(stderr);
            return 2;
        }
    }
    if (optind != argc || o.file.empty()) {
        usage(stderr);
        return 2;
    }
    if (!size_arg.empty()) {
        if (!parse_size(size_arg, o.w, o.h)) {
            std::fprintf(stderr, "maya-testsend: bad --size '%s' (want WxH)\n", size_arg.c_str());
            return 2;
        }
    } else {
        std::string base = o.file.substr(
            o.file.find_last_of('/') == std::string::npos ? 0 : o.file.find_last_of('/') + 1);
        std::smatch m;
        static const std::regex re("([0-9]+)x([0-9]+)");
        if (!std::regex_search(base, m, re) || !parse_size(m[0].str(), o.w, o.h)) {
            std::fprintf(stderr, "maya-testsend: no --size and no WxH in file name '%s'\n",
                         base.c_str());
            return 2;
        }
    }
    return 0;
}

struct ControlState {
    std::atomic<bool> done{false}; // set by main: send BYE and finish
    std::atomic<bool> peer_bye{false};
    std::atomic<bool> peer_gone{false};
    std::atomic<bool> idr_request{false};
    std::atomic<uint64_t> pongs{0}, stats{0}, idr_requests{0};
    std::mutex mu;
    std::vector<int64_t> rtt_us; // guarded by mu
};

void set_rcv_timeout(int fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

// Owns the control socket after CONFIG: PING every 2 s, handles PONG/STATS/REQUEST_IDR/BYE.
void control_loop(int cfd, proto::StreamReassembler &re, uint32_t next_seq, ControlState &st) {
    set_rcv_timeout(cfd, 100);
    uint64_t next_ping = now_us() + 2000000;
    auto send_ctl = [&](uint8_t type, auto payload_struct) {
        std::array<uint8_t, sizeof payload_struct> buf;
        proto::write_payload(payload_struct, buf);
        auto r = send_msg(cfd, type, next_seq++, now_us(), 0, buf, 65536, &g_stop);
        if (!r.ok())
            MAYA_LOG(LogLevel::Debug, kMod, "control send failed: %s", r.error().message.c_str());
        return r.ok();
    };
    bool alive = true;
    while (alive && !st.done.load()) {
        proto::MessageView m;
        while (alive && re.next(m)) {
            switch (m.hdr.type) {
            case MAYA_MSG_PONG: {
                MayaPong p;
                if (!proto::read_payload(m.payload, p))
                    break;
                const int64_t t3 = static_cast<int64_t>(now_us());
                const int64_t rtt = (t3 - static_cast<int64_t>(p.t0_host_us)) -
                                    (static_cast<int64_t>(p.t2_client_tx_us) -
                                     static_cast<int64_t>(p.t1_client_rx_us));
                {
                    std::lock_guard lk(st.mu);
                    st.rtt_us.push_back(rtt);
                }
                ++st.pongs;
                MAYA_LOG(LogLevel::Info, kMod, "PONG rtt=%.3f ms",
                         static_cast<double>(rtt) / 1000.0);
                break;
            }
            case MAYA_MSG_STATS: {
                MayaStats s;
                if (!proto::read_payload(m.payload, s))
                    break;
                ++st.stats;
                MAYA_LOG(LogLevel::Debug, kMod, "STATS recv=%u dec=%u render=%u drop=%u samples=%u",
                         s.frames_recv, s.frames_decoded, s.frames_rendered, s.frames_dropped,
                         s.n_samples);
                break;
            }
            case MAYA_MSG_REQUEST_IDR: {
                MayaRequestIdr r;
                if (!proto::read_payload(m.payload, r))
                    break;
                ++st.idr_requests;
                st.idr_request.store(true);
                MAYA_LOG(LogLevel::Info, kMod, "REQUEST_IDR reason=%u", r.reason);
                break;
            }
            case MAYA_MSG_BYE:
                MAYA_LOG(LogLevel::Info, kMod, "peer sent BYE");
                st.peer_bye.store(true);
                alive = false;
                break;
            default:
                MAYA_LOG(LogLevel::Debug, kMod, "ignoring control message type 0x%02x", m.hdr.type);
            }
        }
        if (!alive)
            break;
        if (re.error() != proto::ProtoError::None) {
            MAYA_LOG(LogLevel::Error, kMod, "control stream error %d",
                     static_cast<int>(re.error()));
            break;
        }
        if (now_us() >= next_ping) {
            MayaPing p{};
            p.t0_host_us = now_us();
            if (!send_ctl(MAYA_MSG_PING, p))
                break;
            next_ping += 2000000;
        }
        auto area = re.write_area();
        ssize_t n = ::recv(cfd, area.data(), area.size(), 0);
        if (n > 0) {
            re.commit(static_cast<std::size_t>(n));
        } else if (n == 0) {
            MAYA_LOG(LogLevel::Info, kMod, "control peer closed");
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            MAYA_LOG(LogLevel::Error, kMod, "control recv: %s", std::strerror(errno));
            break;
        }
    }
    if (!alive || !st.done.load())
        st.peer_gone.store(true);
    // Orderly close: BYE, half-close, then drain so the peer does not see a reset.
    if (!st.peer_bye.load() && !st.peer_gone.load()) {
        MayaBye b{};
        b.reason = MAYA_BYE_REASON_NORMAL;
        send_ctl(MAYA_MSG_BYE, b);
    }
    ::shutdown(cfd, SHUT_WR);
    const uint64_t deadline = now_us() + 1000000;
    char sink[4096];
    while (!st.peer_gone.load() && now_us() < deadline) {
        ssize_t n = ::recv(cfd, sink, sizeof sink, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
            break;
    }
}

void sleep_until_ns(uint64_t t_ns) {
    timespec ts{static_cast<time_t>(t_ns / 1000000000ull), static_cast<long>(t_ns % 1000000000ull)};
    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR &&
           !g_stop.load()) {
    }
}

int64_t percentile(std::vector<int64_t> v, double p) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[static_cast<std::size_t>(p * static_cast<double>(v.size() - 1))];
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

    std::ifstream f(o.file, std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "maya-testsend: cannot open '%s': %s\n", o.file.c_str(),
                     std::strerror(errno));
        return 1;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
    const auto aus = split_aus_hevc(data);
    if (aus.empty()) {
        std::fprintf(stderr, "maya-testsend: no Annex-B access units in '%s'\n", o.file.c_str());
        return 1;
    }
    MAYA_LOG(LogLevel::Info, kMod, "%s: %zu bytes, %zu AUs, %ux%u @ %.1f fps", o.file.c_str(),
             data.size(), aus.size(), o.w, o.h, o.fps);

    auto vl = listen_tcp(o.video_port);
    if (!vl.ok()) {
        std::fprintf(stderr, "maya-testsend: video listen failed: %s\n",
                     vl.error().message.c_str());
        return 1;
    }
    auto cl = listen_tcp(o.control_port);
    if (!cl.ok()) {
        std::fprintf(stderr, "maya-testsend: control listen failed: %s\n",
                     cl.error().message.c_str());
        return 1;
    }
    MAYA_LOG(LogLevel::Info, kMod, "listening on 127.0.0.1:%u (video) and :%u (control)",
             o.video_port, o.control_port);

    auto vfd = accept_one(vl.value().get(), o.accept_timeout_ms);
    if (!vfd.ok()) {
        std::fprintf(stderr, "maya-testsend: video accept: %s\n", vfd.error().message.c_str());
        return 1;
    }
    auto cfd = accept_one(cl.value().get(), o.accept_timeout_ms);
    if (!cfd.ok()) {
        std::fprintf(stderr, "maya-testsend: control accept: %s\n", cfd.error().message.c_str());
        return 1;
    }
    set_nodelay(vfd.value().get());
    set_nodelay(cfd.value().get());
    const int vsock = vfd.value().get();
    const int csock = cfd.value().get();

    // Wait for HELLO on the control socket.
    std::vector<uint8_t> scratch(1u << 20);
    proto::StreamReassembler re{std::span<uint8_t>(scratch)};
    set_rcv_timeout(csock, 100);
    MayaHello hello{};
    {
        const uint64_t deadline = now_us() + static_cast<uint64_t>(o.accept_timeout_ms) * 1000u;
        bool got = false;
        while (!got && !g_stop.load()) {
            proto::MessageView m;
            while (re.next(m)) {
                if (m.hdr.type == MAYA_MSG_HELLO) {
                    if (!proto::read_payload(m.payload, hello)) {
                        std::fprintf(stderr,
                                     "maya-testsend: short HELLO payload (%zu < %zu bytes)\n",
                                     m.payload.size(), sizeof(MayaHello));
                        MayaBye b{};
                        b.reason = MAYA_BYE_REASON_INTERNAL;
                        std::array<uint8_t, sizeof b> bb;
                        proto::write_payload(b, bb);
                        (void)send_msg(csock, MAYA_MSG_BYE, 0, now_us(), 0, bb, 65536, &g_stop);
                        return 1;
                    }
                    got = true;
                    break;
                }
            }
            if (got || re.error() != proto::ProtoError::None)
                break;
            if (now_us() >= deadline) {
                std::fprintf(stderr, "maya-testsend: timed out waiting for HELLO\n");
                return 1;
            }
            auto area = re.write_area();
            ssize_t n = ::recv(csock, area.data(), area.size(), 0);
            if (n > 0) {
                re.commit(static_cast<std::size_t>(n));
            } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                std::fprintf(stderr, "maya-testsend: control closed before HELLO\n");
                return 1;
            }
        }
        if (!got) {
            std::fprintf(stderr, "maya-testsend: no valid HELLO (interrupted or stream error)\n");
            return 1;
        }
    }
    hello.decoder_name[MAYA_DECODER_NAME_LEN - 1] = '\0';
    MAYA_LOG(LogLevel::Info, kMod, "HELLO v%u api=%u panel=%ux%u decoder='%s'", hello.proto_version,
             hello.android_api, hello.panel_w, hello.panel_h, hello.decoder_name);

    uint32_t ctl_seq = 0;
    if (hello.proto_version != MAYA_PROTO_VERSION) {
        MayaBye b{};
        b.reason = MAYA_BYE_REASON_VERSION;
        std::array<uint8_t, sizeof b> buf;
        proto::write_payload(b, buf);
        (void)send_msg(csock, MAYA_MSG_BYE, ctl_seq++, now_us(), 0, buf, 65536, &g_stop);
        std::fprintf(stderr, "maya-testsend: protocol version mismatch (peer %u, ours %u)\n",
                     hello.proto_version, MAYA_PROTO_VERSION);
        return 1;
    }

    MayaConfig cfg{};
    cfg.session_id = 1;
    cfg.codec_fourcc = MAYA_FOURCC_HEVC;
    cfg.enc_w = cfg.logical_w = o.w;
    cfg.enc_h = cfg.logical_h = o.h;
    cfg.color_standard = 1;
    cfg.color_range = o.color_range;
    cfg.scale_filter_hint = 0;
    cfg.link_class = 0;
    {
        std::array<uint8_t, sizeof cfg> buf;
        proto::write_payload(cfg, buf);
        auto r = send_msg(csock, MAYA_MSG_CONFIG, ctl_seq++, now_us(), 0, buf, 65536, &g_stop);
        if (!r.ok()) {
            std::fprintf(stderr, "maya-testsend: CONFIG send failed: %s\n",
                         r.error().message.c_str());
            return 1;
        }
    }

    ControlState st;
    std::thread ctl(control_loop, csock, std::ref(re), ctl_seq, std::ref(st));

    // Video pacing loop.
    const uint64_t period_ns = static_cast<uint64_t>(1e9 / o.fps);
    const uint64_t t0_ns = now_ns();
    uint64_t sent = 0, bytes = 0, corrupted = 0;
    uint32_t seq = 0;
    std::size_t idx = 0;
    std::vector<uint8_t> corrupt_tmp;
    bool video_ok = true;
    while (!g_stop.load() && !st.peer_gone.load() && !st.peer_bye.load()) {
        if (o.frames >= 0 && sent >= static_cast<uint64_t>(o.frames))
            break;
        if (idx >= aus.size()) {
            if (!o.loop)
                break;
            idx = 0;
        }
        if (st.idr_request.exchange(false)) {
            // Resume at the next IRAP at or after idx (wrap to the start when looping).
            std::size_t j = idx;
            while (j < aus.size() && !aus[j].irap)
                ++j;
            if (j < aus.size())
                idx = j;
            else if (o.loop)
                idx = 0;
        }
        sleep_until_ns(t0_ns + sent * period_ns);
        if (g_stop.load())
            break;
        const AccessUnit &au = aus[idx];
        uint32_t flags = 0;
        if (au.irap)
            flags |= MAYA_FLAG_KEYFRAME;
        if (au.has_param_sets)
            flags |= MAYA_FLAG_CODEC_CONFIG;
        std::span<const uint8_t> payload =
            std::span<const uint8_t>(data).subspan(au.offset, au.size);
        // K-14 note: only non-IRAP AUs are damaged (IDR / parameter sets never); the source data
        // stays untouched, a temporary copy is sent instead.
        if (o.corrupt_every != 0 && !au.irap && !au.has_param_sets &&
            sent % o.corrupt_every == o.corrupt_every - 1) {
            corrupt_tmp.assign(payload.begin(), payload.end());
            if (corrupt_au(corrupt_tmp, o.corrupt_kind)) {
                payload = corrupt_tmp;
                ++corrupted;
            }
        }
        auto r =
            send_msg(vsock, MAYA_MSG_VIDEO_AU, seq, now_us(), flags, payload, o.chunk, &g_stop);
        if (!r.ok()) {
            MAYA_LOG(LogLevel::Error, kMod, "video send failed: %s", r.error().message.c_str());
            video_ok = false;
            break;
        }
        ++seq;
        ++sent;
        bytes += payload.size();
        ++idx;
    }
    const double elapsed = static_cast<double>(now_ns() - t0_ns) / 1e9;

    // Orderly shutdown: EOF on video after all data, then BYE on control.
    ::shutdown(vsock, SHUT_WR);
    st.done.store(true);
    ctl.join();

    std::vector<int64_t> rtts;
    {
        std::lock_guard lk(st.mu);
        rtts = st.rtt_us;
    }
    std::printf("testsend: frames=%" PRIu64 " bytes=%" PRIu64 " elapsed_s=%.2f pongs=%" PRIu64
                " rtt_us_p50=%" PRId64 " rtt_us_max=%" PRId64 " stats=%" PRIu64
                " idr_requests=%" PRIu64 " corrupted=%" PRIu64 "\n",
                sent, bytes, elapsed, st.pongs.load(), percentile(rtts, 0.5), percentile(rtts, 1.0),
                st.stats.load(), st.idr_requests.load(), corrupted);
    std::fflush(stdout);
    // A peer that went away without BYE while we still had frames to send is a failure.
    const bool finished = (o.frames >= 0 && sent >= static_cast<uint64_t>(o.frames)) ||
                          (!o.loop && idx >= aus.size());
    if (!video_ok || (!finished && !st.peer_bye.load() && !g_stop.load()))
        return 1;
    return 0;
}
