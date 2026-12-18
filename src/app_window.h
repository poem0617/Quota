#pragma once

#ifdef _WIN32
#include <windows.h>
#else
using HINSTANCE = void*;
using HWND = void*;
#endif

#include "glass_capture.h"
#include "ipc_protocol.h"
#include "otlp_receiver.h"
#include "providers.h"

namespace quota {

class AppWindow {
public:
    explicit AppWindow(HINSTANCE instance);
    ~AppWindow();

    bool initialize();
    int run_message_loop();

private:
    HINSTANCE instance_{nullptr};
    HWND hwnd_{nullptr};
    ipc::UserPrefs prefs_{};
    ProviderManager providers_{};
    OtlpReceiver otlp_{};
    GlassCapture glass_{};
};

}  // namespace quota
