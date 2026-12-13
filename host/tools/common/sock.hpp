// Loopback TCP helpers for maya-testsend / maya-testrecv.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "result.hpp"
#include "unique_fd.hpp"

namespace maya::tools {

// Listens on 127.0.0.1:port with SO_REUSEADDR. Fails clearly if the port is busy.
Result<UniqueFd> listen_tcp(uint16_t port);
// Waits up to timeout_ms for one connection.
Result<UniqueFd> accept_one(int lfd, int timeout_ms);
// Connects to 127.0.0.1:port, retrying every 100 ms until timeout_ms elapses. rcvbuf > 0 sets
// SO_RCVBUF on the socket before connect() (it must precede the handshake to affect the window).
Result<UniqueFd> connect_tcp(uint16_t port, int timeout_ms, int rcvbuf = 0);
bool set_nodelay(int fd);
// Writes everything, handling EINTR and partial writes. False on error / peer closed, or when
// `stop` is set and the write was interrupted (EINTR) or timed out (SO_SNDTIMEO -> EAGAIN).
bool write_all(int fd, std::span<const uint8_t> data, const std::atomic<bool> *stop = nullptr);
// Header + payload; payload is written in pieces of at most `chunk` bytes per write(2).
Result<void> send_msg(int fd, uint8_t type, uint32_t seq, uint64_t t_us, uint32_t flags,
                      std::span<const uint8_t> payload, std::size_t chunk = 65536,
                      const std::atomic<bool> *stop = nullptr);

} // namespace maya::tools
