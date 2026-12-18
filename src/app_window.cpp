#include "app_window.h"

namespace quota {

AppWindow::AppWindow(HINSTANCE instance) : instance_(instance) {}

AppWindow::~AppWindow() {
    glass_.stop();
    otlp_.stop();
}

bool AppWindow::initialize() {
#ifdef _WIN32
    // TODO:
    // 1. Ensure single-instance mutex and initialize COM + Per-Monitor V2 DPI awareness.
    // 2. Create borderless layered/DWM host window & system tray icon (resource ID 100).
    // 3. Load embedded ui/index.html from RT_RCDATA resource ID 101 into WebView2
    //    using user data folder %LOCALAPPDATA%\QuotaMonitor.
    // 4. Wire WebMessageReceived <-> ipc_protocol.h messages and WTS session lock notifications.
    // 5. Start 5-minute provider polling timer and Named Pipe approval server.
    return true;
#else
    return false;
#endif
}

int AppWindow::run_message_loop() {
#ifdef _WIN32
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
#else
    return 0;
#endif
}

}  // namespace quota
