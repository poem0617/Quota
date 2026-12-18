#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wrl.h>
#include <WebView2.h>
#else
using HINSTANCE = void*;
using HWND = void*;
#endif

#include "approvals/server.h"
#include "glass_capture.h"
#include "ipc_protocol.h"
#include "otlp_receiver.h"
#include "prefs_store.h"
#include "providers.h"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace quota {

class AppWindow {
public:
    explicit AppWindow(HINSTANCE instance);
    ~AppWindow();

    bool initialize();
    int run_message_loop();

private:
#ifdef _WIN32
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    bool init_tray_icon();
    void remove_tray_icon();
    void show_tray_menu();
    bool init_webview2();
    void post_json_to_ui(std::string_view utf8_json);
    void handle_web_message(std::string_view utf8_json);
    void push_state_to_ui();
    void trigger_async_refresh(int provider_index = -1);
    void log_startup(std::string_view line) const;
    void check_and_notify_alerts();
    void show_tray_notification(std::string_view title_utf8, std::string_view body_utf8);
    void open_external_url(int provider_index);
    void open_local_doc(const wchar_t* filename) const;
    void sync_autostart_from_registry();
    bool apply_autostart(bool enable) const;
    void apply_topmost();
    void apply_region_message(std::string_view utf8_json);
    void snap_to_nearest_edge();
    void deliver_pending_glass_frame();
    std::wstring load_embedded_ui_html() const;
    std::wstring data_dir_wide() const;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> webview_env_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> webview_controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
    bool tray_added_{false};
    std::atomic<bool> shutting_down_{false};
    std::mutex providers_mu_;
    std::mutex pending_mu_;
    std::string pending_queue_json_;
    std::optional<GlassFrame> pending_glass_frame_;
#endif

    HINSTANCE instance_{nullptr};
    HWND hwnd_{nullptr};
    PrefsStore prefs_store_{};
    ProviderManager providers_{};
    OtlpReceiver otlp_{};
    GlassCapture glass_{};
    approvals::ApprovalServer approvals_{};
};

}  // namespace quota
