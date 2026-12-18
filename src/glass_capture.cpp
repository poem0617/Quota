#include "glass_capture.h"

namespace quota {

bool GlassCapture::start() {
    if (running_) return true;
    ++epoch_;
    // TODO: Initialize D3D11 device + IDXGIOutputDuplication, crop active UI regions
    // at <= 12.5 FPS, apply blur/edge refraction, and send via WebView2 SharedBuffer.
    running_ = true;
    return true;
}

void GlassCapture::stop() {
    if (!running_) return;
    ++epoch_;
    running_ = false;
}

}  // namespace quota
