#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

struct AdbDevice {
    std::string serial, state, usb, product, model; // usb = "1-2" (the "usb:" prefix is dropped)
};

struct AdbOptions {
    std::string host = "127.0.0.1";
    uint16_t port = 5037;
    std::string adb_path; // used only by ensure_server()
    int io_timeout_ms = 2000;
};

// "%04x" + payload (adb host protocol request framing).
std::optional<std::string> adb_frame(std::string_view payload);

// Parses the payload of host:devices-l / host:track-devices.
std::vector<AdbDevice> adb_parse_devices(std::string_view text);

// Minimal adb host protocol client (every call opens a fresh connection, except
// track_devices which holds one). Never throws.
class AdbClient {
  public:
    explicit AdbClient(AdbOptions opts);

    // If the server is unreachable, runs `adb start-server` once (posix_spawn) and retries.
    Result<void> ensure_server();
    Result<std::string> version();
    Result<std::vector<AdbDevice>> devices();
    Result<void> reverse_add(const std::string &serial, const std::string &remote,
                             const std::string &local);
    Result<std::string> reverse_list(const std::string &serial);
    Result<void> reverse_remove_all(const std::string &serial);
    // Runs a shell command (shell: v1), returning raw output until EOF.
    Result<std::string> shell(const std::string &serial, const std::string &cmd);
    // Blocks delivering device snapshots until `stop` becomes true (Ok) or the connection
    // fails (Err). Reacts to `stop` within ~100 ms.
    Result<void> track_devices(const std::function<void(std::vector<AdbDevice>)> &on_update,
                               const std::atomic<bool> &stop);

  private:
    Result<UniqueFd> connect_server();
    // connect + host:transport:<serial> (device-bound socket).
    Result<UniqueFd> connect_transport(const std::string &serial);

    AdbOptions opts_;
};

} // namespace maya
