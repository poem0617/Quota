#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace quota {

struct CaptureRect {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
};

struct GlassFrame {
    std::uint64_t epoch{0};
    std::vector<std::pair<int, int>> dims;   // [rail (w,h), sheet (w,h)]
    std::vector<std::uint8_t> rgba_pixels;   // Concatenated RGBA8888 pixels
};

// Optional DXGI Desktop Duplication + D3D11 refraction pipeline (see README.md):
// - Disabled by default on startup
// - Capped at 12.5 FPS (80 ms interval)
// - Crops rail & sheet rectangles, applies local blur & edge highlight,
//   and delivers RGBA8888 frames for WebView2 SharedBuffer (`sharedbufferreceived`)
// - Stops automatically on lock screen (WTS), hide, exit, or capture failure
class GlassCapture {
public:
    static constexpr double kMaxFps = 12.5;
    static constexpr std::uint32_t kFrameIntervalMs = 80;

    using FrameCallback = std::function<void(GlassFrame&&)>;
    using ErrorCallback = std::function<void(std::uint64_t epoch)>;

    GlassCapture() = default;
    ~GlassCapture() { stop(); }

    GlassCapture(const GlassCapture&) = delete;
    GlassCapture& operator=(const GlassCapture&) = delete;

    void set_callbacks(FrameCallback on_frame, ErrorCallback on_error);
    void set_rects(std::vector<CaptureRect> rects);
    void mark_consumed(std::uint64_t epoch);

    bool start();
    void stop();
    bool is_running() const { return running_.load(); }
    std::uint64_t epoch() const { return epoch_.load(); }

private:
    void capture_loop(std::uint64_t my_epoch);

    mutable std::mutex mu_;
    std::vector<CaptureRect> rects_;
    FrameCallback on_frame_;
    ErrorCallback on_error_;
    std::atomic<bool> running_{false};
    std::atomic<bool> in_flight_{false};
    std::atomic<std::uint64_t> epoch_{0};
    std::thread worker_;
};

}  // namespace quota
