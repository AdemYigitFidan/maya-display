#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>

#include "control_client.hpp"
#include "core/event.hpp"
#include "core/stats.hpp"
#include "core/view_math.hpp"

struct ANativeWindow;

namespace maya::client {

// GLES renderer. A dedicated thread owns the EGL context. Decoded frames arrive through an
// AImageReader (PRIVATE / GPU_SAMPLED), are imported as EGLImages (cached per AHardwareBuffer) and
// drawn through GL_TEXTURE_EXTERNAL_OES. No SurfaceTexture / updateTexImage (K-15).
class Renderer : public CursorSink {
  public:
    explicit Renderer(Stats &stats);
    ~Renderer() override;
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // Starts the render thread and creates the EGL context. Returns false if EGL/GLES setup fails.
    bool start();
    // Joins the render thread and releases every GL/EGL/AImage resource. Idempotent.
    void stop();

    // Creates the AImageReader on the render thread (synchronous). The previous reader, its held
    // image and the EGLImage cache are destroyed first, so the caller must have stopped the codec
    // that targeted the previous window. The returned window is owned by the reader; do NOT
    // release it. Returns nullptr on failure or when not started.
    ANativeWindow *prepare_reader(uint16_t w, uint16_t h);

    // Takes ownership of one reference to `win` (the renderer releases it). nullptr drops the
    // current surface; the call returns only after the render thread no longer uses the window.
    void set_surface(ANativeWindow *win);

    // Logical (host) desktop size, used to map cursor coordinates.
    void set_logical(uint16_t w, uint16_t h);

    void on_cursor_shape(const MayaCursorShape &shape, std::span<const uint8_t> argb) override;
    void on_cursor_pos(const MayaCursorPos &pos) override;

  private:
    struct Impl;
    enum class CmdKind : uint8_t { None, Prepare, Surface };

    void thread_main();
    bool run_cmd(CmdKind kind, uint16_t w, uint16_t h, ANativeWindow *win, ANativeWindow **out);

    Stats &stats_;
    Event event_;
    std::thread thread_;

    // Command hand-off (cold path).
    std::mutex caller_mu_; // serializes callers
    std::mutex mu_;
    std::condition_variable cv_;
    bool running_ = false;
    bool init_done_ = false;
    bool pending_ = false;
    CmdKind cmd_kind_ = CmdKind::None;
    uint16_t cmd_w_ = 0, cmd_h_ = 0;
    ANativeWindow *cmd_win_ = nullptr;
    ANativeWindow *cmd_result_ = nullptr;
    std::atomic<bool> stop_{false};

    std::atomic<uint32_t> logical_w_{0}, logical_h_{0};

    // Cursor state, written by the control thread, consumed by the render thread.
    static constexpr int kCursorMax = 256;
    std::mutex cursor_mu_;
    std::array<uint8_t, kCursorMax * kCursorMax * 4> cursor_rgba_{};
    uint16_t cursor_w_ = 0, cursor_h_ = 0;
    int16_t cursor_hot_x_ = 0, cursor_hot_y_ = 0;
    bool cursor_shape_dirty_ = false;
    MayaCursorPos cursor_pos_{};
    bool cursor_dirty_ = false;
};

} // namespace maya::client
