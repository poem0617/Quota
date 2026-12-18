#include "app_window.h"

#include "json_mini.h"

#ifdef _WIN32
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>
#endif

#include <filesystem>
#include <string>

namespace quota {

#ifdef _WIN32
namespace {

constexpr wchar_t kWindowClassName[] = L"QuotaMonitorHostWindow";
constexpr UINT kTrayIconId = 1;
constexpr UINT kMsgTrayCallback = WM_APP + 1;
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshIntervalMs = 5 * 60 * 1000;

constexpr UINT kCmdShowHide = 1001;
constexpr UINT kCmdRefreshAll = 1002;
constexpr UINT kCmdSettings = 1003;
constexpr UINT kCmdExit = 1004;

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

}  // namespace
#endif

AppWindow::AppWindow(HINSTANCE instance) : instance_(instance) {}

AppWindow::~AppWindow() {
    glass_.stop();
    otlp_.stop();
#ifdef _WIN32
    if (hwnd_) {
        KillTimer(hwnd_, kRefreshTimerId);
        WTSUnRegisterSessionNotification(hwnd_);
    }
    remove_tray_icon();
    if (webview_controller_) {
        webview_controller_->Close();
        webview_controller_.Reset();
    }
    webview_.Reset();
    CoUninitialize();
#endif
}

bool AppWindow::initialize() {
#ifdef _WIN32
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const std::wstring dir = data_dir_wide();
    if (!dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dir), ec);
        otlp_.set_data_dir(std::filesystem::path(dir));
        prefs_store_.set_data_dir(std::filesystem::path(dir));
        prefs_store_.load();
    }
    providers_.set_otlp_receiver(&otlp_);
    providers_.load_deepseek_key();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AppWindow::wnd_proc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(100));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kWindowClassName,
        L"Quota",
        WS_POPUP,
        0, 0, sw, sh,
        nullptr,
        nullptr,
        instance_,
        this);
    if (!hwnd_) return false;

    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    init_tray_icon();
    SetTimer(hwnd_, kRefreshTimerId, kRefreshIntervalMs, nullptr);

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd_);

    return init_webview2();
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

#ifdef _WIN32

std::wstring AppWindow::data_dir_wide() const {
    PWSTR local_app_data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) || !local_app_data) {
        return {};
    }
    std::wstring path(local_app_data);
    CoTaskMemFree(local_app_data);
    path += L"\\QuotaMonitor";
    return path;
}

std::wstring AppWindow::load_embedded_ui_html() const {
    HRSRC res = FindResourceW(instance_, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!res) return {};
    HGLOBAL mem = LoadResource(instance_, res);
    if (!mem) return {};
    const DWORD size = SizeofResource(instance_, res);
    const void* ptr = LockResource(mem);
    if (!ptr || size == 0) return {};
    return utf8_to_wide(std::string_view(static_cast<const char*>(ptr), size));
}

bool AppWindow::init_tray_icon() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayCallback;
    nid.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(100));
    lstrcpynW(nid.szTip, L"Quota 额度助手", ARRAYSIZE(nid.szTip));
    tray_added_ = Shell_NotifyIconW(NIM_ADD, &nid) == TRUE;
    return tray_added_;
}

void AppWindow::remove_tray_icon() {
    if (!tray_added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    tray_added_ = false;
}

void AppWindow::show_tray_menu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kCmdShowHide, IsWindowVisible(hwnd_) ? L"隐藏悬浮条" : L"显示悬浮条");
    AppendMenuW(menu, MF_STRING, kCmdRefreshAll, L"刷新全部");
    AppendMenuW(menu, MF_STRING, kCmdSettings, L"设置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"退出");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

bool AppWindow::init_webview2() {
    const std::wstring udf = data_dir_wide();
    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        udf.empty() ? nullptr : udf.c_str(),
        nullptr,
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) return result;
                return env->CreateCoreWebView2Controller(
                    hwnd_,
                    Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this](HRESULT ctrl_hr, ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(ctrl_hr) || !controller) return ctrl_hr;
                            webview_controller_ = controller;
                            webview_controller_->get_CoreWebView2(&webview_);

                            RECT bounds{};
                            GetClientRect(hwnd_, &bounds);
                            webview_controller_->put_Bounds(bounds);

                            if (webview_) {
                                EventRegistrationToken token{};
                                webview_->add_WebMessageReceived(
                                    Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                        [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                            LPWSTR raw = nullptr;
                                            if (SUCCEEDED(args->get_WebMessageAsJson(&raw)) && raw) {
                                                handle_web_message(wide_to_utf8(raw));
                                                CoTaskMemFree(raw);
                                            }
                                            return S_OK;
                                        })
                                        .Get(),
                                    &token);

                                const std::wstring html = load_embedded_ui_html();
                                if (!html.empty()) {
                                    webview_->NavigateToString(html.c_str());
                                }
                            }
                            return S_OK;
                        })
                        .Get());
            })
            .Get());
    return SUCCEEDED(hr);
}

void AppWindow::post_json_to_ui(std::string_view utf8_json) {
    if (!webview_) return;
    const std::wstring wjson = utf8_to_wide(utf8_json);
    webview_->PostWebMessageAsJson(wjson.c_str());
}

void AppWindow::push_state_to_ui() {
    post_json_to_ui(providers_.serialize_state_message_json(otlp_.is_running()));
}

void AppWindow::apply_topmost() {
    if (!hwnd_) return;
    const HWND z = prefs_store_.prefs().topmost ? HWND_TOPMOST : HWND_NOTOPMOST;
    SetWindowPos(hwnd_, z, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void AppWindow::handle_web_message(std::string_view utf8_json) {
    json::Value msg;
    if (!json::parse(utf8_json, msg) || !msg.is_object()) return;
    const auto* t = msg.find("type");
    if (!t || !t->is_string()) return;
    const std::string& type = t->as_string();

    if (type == "ready") {
        apply_topmost();
        post_json_to_ui(prefs_store_.serialize_prefs_message());
        post_json_to_ui(prefs_store_.serialize_place_message());
        providers_.refresh_all();
        push_state_to_ui();
    } else if (type == "prefs") {
        if (prefs_store_.apply_prefs_message(utf8_json)) {
            prefs_store_.save();
            apply_topmost();
        }
    } else if (type == "edge") {
        if (const auto* e = msg.find("edge"); e && e->is_string() && prefs_store_.set_edge(e->as_string())) {
            prefs_store_.save();
            post_json_to_ui(prefs_store_.serialize_place_message());
        }
    } else if (type == "usage") {
        if (otlp_.is_running()) {
            otlp_.stop();
        } else {
            otlp_.start(OtlpReceiver::kDefaultPort);
        }
        post_json_to_ui(std::string(R"({"type":"usage","on":)") + (otlp_.is_running() ? "true}" : "false}"));
        providers_.refresh_one(ipc::ProviderId::ClaudeCode);
        push_state_to_ui();
    } else if (type == "clearUsage") {
        otlp_.clear();
        providers_.refresh_one(ipc::ProviderId::ClaudeCode);
        push_state_to_ui();
    } else if (type == "refresh") {
        std::int64_t idx = -1;
        if (json::as_int64(msg.find("i"), idx) && idx >= 0 && idx < 4) {
            providers_.refresh_one(static_cast<ipc::ProviderId>(idx));
        } else {
            providers_.refresh_all();
        }
        push_state_to_ui();
    } else if (type == "key") {
        const auto* v = msg.find("value");
        const bool ok = v && v->is_string() && providers_.save_deepseek_key(v->as_string());
        post_json_to_ui(ok ? R"({"type":"saved","ok":true})" : R"({"type":"saved","ok":false})");
        if (ok) {
            providers_.refresh_one(ipc::ProviderId::DeepSeek);
            push_state_to_ui();
        }
    } else if (type == "forget") {
        providers_.delete_deepseek_key();
        push_state_to_ui();
    } else if (type == "optics") {
        const auto* en = msg.find("enable");
        const bool want = en && en->is_bool() && en->as_bool();
        if (want) {
            glass_.start();
        } else {
            glass_.stop();
        }
        post_json_to_ui(std::string(R"({"type":"optics","on":)") +
                        (glass_.is_running() ? "true" : "false") +
                        R"(,"epoch":)" + std::to_string(glass_.epoch()) + "}");
    } else if (type == "menu") {
        show_tray_menu();
    } else if (type == "hide") {
        glass_.stop();
        ShowWindow(hwnd_, SW_HIDE);
    } else if (type == "exit") {
        PostQuitMessage(0);
    }
}

LRESULT CALLBACK AppWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handle_message(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT AppWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            if (webview_controller_) {
                RECT bounds{};
                GetClientRect(hwnd_, &bounds);
                webview_controller_->put_Bounds(bounds);
            }
            return 0;
        case WM_TIMER:
            if (wp == kRefreshTimerId) {
                providers_.refresh_all();
                push_state_to_ui();
            }
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK) {
                glass_.stop();
                post_json_to_ui(R"({"type":"optics","on":false,"epoch":0})");
            }
            return 0;
        case kMsgTrayCallback:
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_tray_menu();
            } else if (lp == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case kCmdShowHide:
                    ShowWindow(hwnd_, IsWindowVisible(hwnd_) ? SW_HIDE : SW_SHOWNOACTIVATE);
                    return 0;
                case kCmdRefreshAll:
                    providers_.refresh_all();
                    push_state_to_ui();
                    return 0;
                case kCmdSettings:
                    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                    post_json_to_ui(R"({"type":"settings"})");
                    return 0;
                case kCmdExit:
                    DestroyWindow(hwnd_);
                    return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

#endif

}  // namespace quota
