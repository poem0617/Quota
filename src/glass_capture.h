#pragma once

#include <cstdint>

namespace quota {

// Optional DXGI Desktop Duplication + D3D11 refraction pipeline (see README.md):
// - Disabled by default on startup
// - Capped at 12.5 FPS (80 ms interval)
// - Crops rail & sheet rectangles, applies blur & edge refraction locally,
//   and posts RGBA8888 pixels to WebView2 via SharedBuffer (`sharedbufferreceived`)
// - Stops automatically on lock screen (WTS), hide, exit, or capture failure
class GlassCapture {
public:
    static constexpr double kMaxFps = 12.5;
    static constexpr std::uint32_t kFrameIntervalMs = 80;

    GlassCapture() = default;
    ~GlassCapture() { stop(); }

    bool start();
    void stop();
    bool is_running() const { return running_; }
    std::uint64_t epoch() const { return epoch_; }

private:
    bool running_{false};
    std::uint64_t epoch_{0};
};

}  // namespace quota
