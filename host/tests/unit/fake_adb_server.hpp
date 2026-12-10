#pragma once
// Scripted fake adb server for unit tests. Listens on 127.0.0.1:<ephemeral>.
// A scenario is a list of connections; the n-th connection that sends at least one request
// follows the n-th scripted Conn (a connection that closes without sending anything does not
// consume one). Each Step reads one request frame ("%04x"+payload), records it, and writes
// `reply`. After the last step the connection is held open until the peer closes (or the
// server stops), unless a step had close_after.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "unique_fd.hpp"

namespace maya::test {

struct FakeStep {
    std::string expect_request; // empty = accept anything; mismatch -> FAIL "unexpected request"
    std::string reply;
    bool close_after = false;
};
using FakeConn = std::vector<FakeStep>;

class FakeAdbServer {
  public:
    FakeAdbServer() { start(); }
    explicit FakeAdbServer(std::vector<FakeConn> scenario) : scenario_(std::move(scenario)) {
        start();
    }
    ~FakeAdbServer() { stop(); }
    FakeAdbServer(const FakeAdbServer &) = delete;
    FakeAdbServer &operator=(const FakeAdbServer &) = delete;

    uint16_t port() const { return port_; }
    void add_connection(FakeConn c) {
        std::lock_guard<std::mutex> lk(mu_);
        scenario_.push_back(std::move(c));
    }
    // Simulates a connection drop: each connection writes at most n reply bytes, then closes.
    void drop_after_bytes(size_t n) { drop_after_.store(n); }
    std::vector<std::string> requests() const {
        std::lock_guard<std::mutex> lk(mu_);
        return requests_;
    }
    size_t accepted() const { return accepted_.load(); }

    void stop() {
        if (!th_.joinable())
            return;
        uint64_t one = 1;
        (void)!::write(wake_.get(), &one, sizeof one);
        th_.join();
    }

    // Frames a payload the way adb replies do: "%04x" + payload.
    static std::string frame(const std::string &p) {
        char h[8];
        std::snprintf(h, sizeof h, "%04x", static_cast<unsigned>(p.size()));
        return std::string(h, 4) + p;
    }

  private:
    void start() {
        lfd_.reset(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        int one = 1;
        ::setsockopt(lfd_.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (::bind(lfd_.get(), reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 ||
            ::listen(lfd_.get(), 8) != 0)
            std::abort();
        socklen_t sl = sizeof a;
        ::getsockname(lfd_.get(), reinterpret_cast<sockaddr *>(&a), &sl);
        port_ = ntohs(a.sin_port);
        wake_.reset(::eventfd(0, EFD_CLOEXEC));
        th_ = std::thread([this] { loop(); });
    }

    bool wait_fd(int fd, int ms) {
        pollfd p[2] = {{fd, POLLIN, 0}, {wake_.get(), POLLIN, 0}};
        int r = ::poll(p, 2, ms);
        return r > 0 && (p[0].revents & (POLLIN | POLLHUP | POLLERR)) && !(p[1].revents & POLLIN);
    }
    bool stopped() {
        pollfd p{wake_.get(), POLLIN, 0};
        return ::poll(&p, 1, 0) > 0;
    }

    // Reads n bytes; false on EOF/timeout/stop.
    bool read_n(int fd, char *buf, size_t n, int ms) {
        size_t got = 0;
        while (got < n) {
            if (!wait_fd(fd, ms))
                return false;
            ssize_t r = ::recv(fd, buf + got, n - got, 0);
            if (r <= 0)
                return false;
            got += static_cast<size_t>(r);
        }
        return true;
    }

    bool read_request(int fd, std::string &out, int first_ms) {
        char h[4];
        if (!read_n(fd, h, 4, first_ms))
            return false;
        size_t len = std::stoul(std::string(h, 4), nullptr, 16);
        out.assign(len, '\0');
        return len == 0 || read_n(fd, out.data(), len, 3000);
    }

    // Returns false if the connection must be closed after this write.
    bool write_reply(int fd, const std::string &data, size_t &budget) {
        size_t n = std::min(data.size(), budget);
        size_t sent = 0;
        while (sent < n) {
            ssize_t w = ::send(fd, data.data() + sent, n - sent, MSG_NOSIGNAL);
            if (w <= 0)
                return false;
            sent += static_cast<size_t>(w);
        }
        budget -= n;
        return n == data.size();
    }

    void serve(UniqueFd conn) {
        const int fd = conn.get();
        size_t budget = drop_after_.load();
        FakeConn script;
        bool have_script = false;
        size_t step = 0;
        for (;;) {
            std::string req;
            if (!read_request(fd, req, have_script && step >= script.size() ? 5000 : 3000))
                return;
            if (!have_script) {
                std::lock_guard<std::mutex> lk(mu_);
                if (next_conn_ < scenario_.size())
                    script = scenario_[next_conn_++];
                have_script = true;
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                requests_.push_back(req);
            }
            if (step >= script.size())
                return;
            const FakeStep &s = script[step++];
            if (!s.expect_request.empty() && s.expect_request != req) {
                size_t big = SIZE_MAX;
                write_reply(fd, "FAIL" + frame("unexpected request"), big);
                return;
            }
            if (!write_reply(fd, s.reply, budget) || s.close_after)
                return;
            if (step >= script.size()) {
                // Hold open until the peer closes or the server stops.
                char c;
                while (wait_fd(fd, 5000)) {
                    if (::recv(fd, &c, 1, 0) <= 0)
                        return;
                }
                return;
            }
        }
    }

    void loop() {
        for (;;) {
            if (!wait_fd(lfd_.get(), -1))
                return;
            int c = ::accept4(lfd_.get(), nullptr, nullptr, SOCK_CLOEXEC);
            if (c < 0)
                continue;
            accepted_.fetch_add(1);
            serve(UniqueFd(c));
            if (stopped())
                return;
        }
    }

    UniqueFd lfd_, wake_;
    uint16_t port_ = 0;
    std::thread th_;
    mutable std::mutex mu_;
    std::vector<FakeConn> scenario_;
    size_t next_conn_ = 0;
    std::vector<std::string> requests_;
    std::atomic<size_t> drop_after_{SIZE_MAX};
    std::atomic<size_t> accepted_{0};
};

} // namespace maya::test
