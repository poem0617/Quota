#include "app_window.h"

#include "json_mini.h"

#ifdef _WIN32
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>
#endif

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace quota {

#ifdef _WIN32
namespace {

constexpr wchar_t kWindowClassName[] = L"QuotaMonitorHostWindow";
constexpr UINT kTrayIconId = 1;
constexpr UINT kMsgTrayCallback = WM_APP + 1;
constexpr UINT kMsgApprovalQueue = WM_APP + 2;
constexpr UINT kMsgGlassFrame = WM_APP + 3;
constexpr UINT kMsgGlassError = WM_APP + 4;
constexpr UINT kMsgProvidersUpdated = WM_APP + 5;
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshIntervalMs = 5 * 60 * 1000;

constexpr UINT kCmdShowHide = 1001;
constexpr UINT kCmdRefreshAll = 1002;
constexpr UINT kCmdApprovals = 1003;
constexpr UINT kCmdSettings = 1004;
constexpr UINT kCmdExit = 1005;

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
#ifdef _WIN32
    shutting_down_.store(true);
#endif
    glass_.stop();
    approvals_.stop();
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
    webview_env_.Reset();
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
        providers_.set_data_dir(std::filesystem::path(dir));
        providers_.load_history();
    }
    sync_autostart_from_registry();
    log_startup("initialize: start");
    providers_.set_otlp_receiver(&otlp_);
    providers_.set_claude_sources(prefs_store_.prefs().claude_sub_enabled,
                                  prefs_store_.prefs().claude_relay_enabled);
    providers_.load_deepseek_accounts();
    providers_.load_claude_relay();
    providers_.load_claude_oauth_token();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AppWindow::wnd_proc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(100));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log_startup("initialize: RegisterClassExW failed");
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
    if (!hwnd_) {
        log_startup("initialize: CreateWindowExW failed");
        return false;
    }

    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);

    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    init_tray_icon();
    SetTimer(hwnd_, kRefreshTimerId, kRefreshIntervalMs, nullptr);

    approvals_.set_on_queue_changed([this](const std::vector<approvals::ApprovalRequest>& q, bool popup) {
        std::string msg = approvals::serialize_queue_message_json(q, popup, false);
        {
            std::lock_guard<std::mutex> lock(pending_mu_);
            pending_queue_json_ = std::move(msg);
        }
        if (hwnd_) PostMessageW(hwnd_, kMsgApprovalQueue, 0, 0);
    });
    approvals_.start();

    glass_.set_callbacks(
        [this](GlassFrame&& frame) {
            {
                std::lock_guard<std::mutex> lock(pending_mu_);
                pending_glass_frame_ = std::move(frame);
            }
            if (hwnd_) PostMessageW(hwnd_, kMsgGlassFrame, 0, 0);
        },
        [this](std::uint64_t) {
            if (hwnd_) PostMessageW(hwnd_, kMsgGlassError, 0, 0);
        });

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd_);

    const bool ok = init_webview2();
    if (!ok) {
        log_startup("initialize: CreateCoreWebView2EnvironmentWithOptions failed");
        MessageBoxW(nullptr,
                    L"无法初始化 Microsoft Edge WebView2 运行时。\n请确认已安装 WebView2 Runtime 后重试。",
                    L"Quota 额度助手", MB_OK | MB_ICONERROR);
    }
    return ok;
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
    AppendMenuW(menu, MF_STRING, kCmdApprovals, L"处理待审批");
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
                if (FAILED(result) || !env) {
                    log_startup("init_webview2: environment callback failed");
                    MessageBoxW(nullptr,
                                L"WebView2 环境创建失败，请检查 Microsoft Edge WebView2 运行时是否正常安装。",
                                L"Quota 额度助手", MB_OK | MB_ICONERROR);
                    return result;
                }
                log_startup("init_webview2: environment ready");
                webview_env_ = env;
                return env->CreateCoreWebView2Controller(
                    hwnd_,
                    Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this](HRESULT ctrl_hr, ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(ctrl_hr) || !controller) {
                                log_startup("init_webview2: controller callback failed");
                                return ctrl_hr;
                            }
                            log_startup("init_webview2: controller ready");
                            webview_controller_ = controller;
                            webview_controller_->get_CoreWebView2(&webview_);

                            // Transparent WebView2 background for floating capsule + click-through regions.
                            Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(webview_controller_.As(&ctrl2)) && ctrl2) {
                                COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
                                ctrl2->put_DefaultBackgroundColor(transparent);
                            }

                            RECT bounds{};
                            GetClientRect(hwnd_, &bounds);
                            webview_controller_->put_Bounds(bounds);
                            webview_controller_->put_IsVisible(TRUE);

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
                                    log_startup("init_webview2: NavigateToString");
                                    webview_->NavigateToString(html.c_str());
                                } else {
                                    log_startup("init_webview2: embedded UI resource 101 empty!");
                                }
                            }
                            return S_OK;
                        })
                        .Get());
            })
            .Get());
    return SUCCEEDED(hr);
}

void AppWindow::log_startup(std::string_view line) const {
    const std::wstring dir = data_dir_wide();
    if (dir.empty()) return;
    std::ofstream out(std::filesystem::path(dir) / "startup.log", std::ios::app);
    if (out) out << line << "\n";
}

void AppWindow::post_json_to_ui(std::string_view utf8_json) {
    if (!webview_) return;
    const std::wstring wjson = utf8_to_wide(utf8_json);
    webview_->PostWebMessageAsJson(wjson.c_str());
}

void AppWindow::push_state_to_ui() {
    std::string state_json;
    {
        std::lock_guard<std::mutex> lock(providers_mu_);
        state_json = providers_.serialize_state_message_json(otlp_.is_running());
    }
    post_json_to_ui(state_json);
    check_and_notify_alerts();
}

void AppWindow::trigger_async_refresh(int provider_index) {
    std::thread([this, provider_index]() {
        if (shutting_down_.load()) return;
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            if (provider_index >= 0 && provider_index < 4) {
                providers_.refresh_one(static_cast<ipc::ProviderId>(provider_index));
            } else {
                providers_.refresh_all();
            }
        }
        if (!shutting_down_.load() && hwnd_) {
            PostMessageW(hwnd_, kMsgProvidersUpdated, 0, 0);
        }
    }).detach();
}

void AppWindow::check_and_notify_alerts() {
    if (!prefs_store_.prefs().alerts) return;
    std::vector<QuotaAlert> alerts;
    {
        std::lock_guard<std::mutex> lock(providers_mu_);
        alerts = providers_.collect_new_alerts();
    }
    for (const auto& a : alerts) {
        show_tray_notification(a.title, a.body);
    }
}

void AppWindow::show_tray_notification(std::string_view title_utf8, std::string_view body_utf8) {
    if (!tray_added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    const std::wstring wt = utf8_to_wide(title_utf8);
    const std::wstring wb = utf8_to_wide(body_utf8);
    lstrcpynW(nid.szInfoTitle, wt.c_str(), ARRAYSIZE(nid.szInfoTitle));
    lstrcpynW(nid.szInfo, wb.c_str(), ARRAYSIZE(nid.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void AppWindow::open_external_url(int provider_index) {
    if (provider_index == 1) {
        std::wstring url = L"https://claude.ai/settings/usage";
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            if (providers_.claude_relay_enabled() && providers_.has_claude_relay()) {
                url = utf8_to_wide(providers_.claude_relay_url());
            }
        }
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    static constexpr const wchar_t* kUrls[4] = {
        L"https://chatgpt.com/codex",
        L"https://claude.ai/settings/usage",
        L"https://antigravity.google",
        L"https://platform.deepseek.com",
    };
    if (provider_index < 0 || provider_index >= 4) return;
    ShellExecuteW(nullptr, L"open", kUrls[provider_index], nullptr, nullptr, SW_SHOWNORMAL);
}

void AppWindow::open_local_doc(const wchar_t* filename) const {
    wchar_t exe_path[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) == 0) return;
    const std::filesystem::path doc = std::filesystem::path(exe_path).parent_path() / filename;
    ShellExecuteW(nullptr, L"open", doc.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void AppWindow::sync_autostart_from_registry() {
    HKEY hKey = nullptr;
    bool enabled = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &hKey) ==
        ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD size = 0;
        if (RegQueryValueExW(hKey, L"QuotaMonitor", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t)) {
            enabled = true;
        }
        RegCloseKey(hKey);
    }
    prefs_store_.set_autostart(enabled);
}

bool AppWindow::apply_autostart(bool enable) const {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enable) {
        wchar_t exe_path[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) > 0) {
            const std::wstring value = L"\"" + std::wstring(exe_path) + L"\"";
            const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
            ok = RegSetValueExW(hKey, L"QuotaMonitor", 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(value.c_str()), bytes) == ERROR_SUCCESS;
        }
    } else {
        const LSTATUS st = RegDeleteValueW(hKey, L"QuotaMonitor");
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(hKey);
    return ok;
}

void AppWindow::apply_topmost() {
    if (!hwnd_) return;
    const HWND z = prefs_store_.prefs().topmost ? HWND_TOPMOST : HWND_NOTOPMOST;
    SetWindowPos(hwnd_, z, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void AppWindow::apply_region_message(std::string_view utf8_json) {
    if (!hwnd_) return;
    json::Value msg;
    if (!json::parse(utf8_json, msg) || !msg.is_object()) return;

    std::vector<CaptureRect> glass_rects;
    HRGN combined = nullptr;

    auto add_rect = [&](const json::Value& arr, bool include_in_glass) {
        if (!arr.is_array() || arr.as_array().size() < 4) return;
        std::int64_t x = 0, y = 0, w = 0, h = 0;
        if (!json::as_int64(&arr.as_array()[0], x) || !json::as_int64(&arr.as_array()[1], y) ||
            !json::as_int64(&arr.as_array()[2], w) || !json::as_int64(&arr.as_array()[3], h)) {
            return;
        }
        if (w <= 0 || h <= 0) return;
        if (include_in_glass) {
            glass_rects.push_back(CaptureRect{static_cast<int>(x), static_cast<int>(y),
                                              static_cast<int>(w), static_cast<int>(h)});
        }
        std::int64_t radius = 0;
        if (arr.as_array().size() >= 5) {
            json::as_int64(&arr.as_array()[4], radius);
        }
        HRGN r = radius > 0
                     ? CreateRoundRectRgn(static_cast<int>(x), static_cast<int>(y),
                                          static_cast<int>(x + w + 1), static_cast<int>(y + h + 1),
                                          static_cast<int>(radius * 2), static_cast<int>(radius * 2))
                     : CreateRectRgn(static_cast<int>(x), static_cast<int>(y),
                                     static_cast<int>(x + w), static_cast<int>(y + h));
        if (!combined) {
            combined = r;
        } else {
            CombineRgn(combined, combined, r, RGN_OR);
            DeleteObject(r);
        }
    };

    if (const auto* rects = msg.find("rects"); rects && rects->is_array()) {
        for (const auto& item : rects->as_array()) {
            add_rect(item, true);
        }
    }
    if (const auto* clip = msg.find("clip")) {
        add_rect(*clip, false);
    }

    glass_.set_rects(std::move(glass_rects));
    if (combined) {
        // SetWindowRgn takes ownership of `combined` on success.
        if (!SetWindowRgn(hwnd_, combined, TRUE)) {
            DeleteObject(combined);
        }
    }
}

void AppWindow::snap_to_nearest_edge() {
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    const int sw = std::max(1, GetSystemMetrics(SM_CXSCREEN));
    const int sh = std::max(1, GetSystemMetrics(SM_CYSCREEN));

    const int d_left = pt.x;
    const int d_right = sw - pt.x;
    const int d_top = pt.y;
    const int d_bottom = sh - pt.y;
    const int best = std::min({d_left, d_right, d_top, d_bottom});

    if (best == d_left) {
        prefs_store_.set_edge("left");
        prefs_store_.set_anchor(static_cast<double>(pt.y) / static_cast<double>(sh));
    } else if (best == d_right) {
        prefs_store_.set_edge("right");
        prefs_store_.set_anchor(static_cast<double>(pt.y) / static_cast<double>(sh));
    } else if (best == d_top) {
        prefs_store_.set_edge("top");
        prefs_store_.set_anchor(static_cast<double>(pt.x) / static_cast<double>(sw));
    } else {
        prefs_store_.set_edge("bottom");
        prefs_store_.set_anchor(static_cast<double>(pt.x) / static_cast<double>(sw));
    }
    prefs_store_.save();
    post_json_to_ui(prefs_store_.serialize_place_message());
    post_json_to_ui(R"({"type":"drop"})");
}

void AppWindow::deliver_pending_glass_frame() {
    std::optional<GlassFrame> frame;
    {
        std::lock_guard<std::mutex> lock(pending_mu_);
        frame = std::move(pending_glass_frame_);
        pending_glass_frame_.reset();
    }
    if (!frame || frame->rgba_pixels.empty() || !webview_env_ || !webview_) return;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment12> env12;
    Microsoft::WRL::ComPtr<ICoreWebView2_17> wv17;
    if (FAILED(webview_env_.As(&env12)) || !env12 || FAILED(webview_.As(&wv17)) || !wv17) {
        glass_.mark_consumed(frame->epoch);
        return;
    }

    Microsoft::WRL::ComPtr<ICoreWebView2SharedBuffer> shared;
    if (FAILED(env12->CreateSharedBuffer(frame->rgba_pixels.size(), &shared)) || !shared) {
        glass_.mark_consumed(frame->epoch);
        return;
    }

    BYTE* dst = nullptr;
    if (SUCCEEDED(shared->get_Buffer(&dst)) && dst) {
        std::memcpy(dst, frame->rgba_pixels.data(), frame->rgba_pixels.size());
        std::ostringstream meta;
        meta << "{\"epoch\":" << frame->epoch << ",\"dims\":[";
        for (std::size_t i = 0; i < frame->dims.size(); ++i) {
            if (i > 0) meta << ",";
            meta << "[" << frame->dims[i].first << "," << frame->dims[i].second << "]";
        }
        meta << "]}";
        const std::wstring wmeta = utf8_to_wide(meta.str());
        if (FAILED(wv17->PostSharedBufferToScript(shared.Get(),
                                                  COREWEBVIEW2_SHARED_BUFFER_ACCESS_READ_ONLY,
                                                  wmeta.c_str()))) {
            glass_.mark_consumed(frame->epoch);
        }
    } else {
        glass_.mark_consumed(frame->epoch);
    }
    shared->Close();
}

void AppWindow::handle_web_message(std::string_view utf8_json) {
    json::Value msg;
    if (!json::parse(utf8_json, msg) || !msg.is_object()) return;
    const auto* t = msg.find("type");
    if (!t || !t->is_string()) return;
    const std::string& type = t->as_string();

    if (type == "ready") {
        log_startup("handle_web_message: ready");
        apply_topmost();
        post_json_to_ui(prefs_store_.serialize_prefs_message());
        post_json_to_ui(prefs_store_.serialize_place_message());
        push_state_to_ui();
        trigger_async_refresh(-1);
        const auto q = approvals_.snapshot();
        if (!q.empty()) {
            post_json_to_ui(approvals::serialize_queue_message_json(q, true, true));
        }
    } else if (type == "region") {
        apply_region_message(utf8_json);
    } else if (type == "drag") {
        // Release region clipping during drag so the floating capsule can move freely across the screen.
        SetWindowRgn(hwnd_, nullptr, TRUE);
    } else if (type == "drop") {
        snap_to_nearest_edge();
    } else if (type == "prefs") {
        const bool old_sub = prefs_store_.prefs().claude_sub_enabled;
        const bool old_relay = prefs_store_.prefs().claude_relay_enabled;
        if (prefs_store_.apply_prefs_message(utf8_json)) {
            prefs_store_.save();
            apply_topmost();
            apply_autostart(prefs_store_.prefs().autostart);
            const bool new_sub = prefs_store_.prefs().claude_sub_enabled;
            const bool new_relay = prefs_store_.prefs().claude_relay_enabled;
            if (old_sub != new_sub || old_relay != new_relay) {
                {
                    std::lock_guard<std::mutex> lock(providers_mu_);
                    providers_.set_claude_sources(new_sub, new_relay);
                }
                push_state_to_ui();
                trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
            }
        }
    } else if (type == "edge") {
        if (const auto* e = msg.find("edge"); e && e->is_string() && prefs_store_.set_edge(e->as_string())) {
            prefs_store_.save();
            post_json_to_ui(prefs_store_.serialize_place_message());
        }
    } else if (type == "decision") {
        const auto* id = msg.find("id");
        const auto* allow = msg.find("allow");
        if (id && id->is_string() && allow && allow->is_bool()) {
            const bool ok = approvals_.resolve(id->as_string(), allow->as_bool());
            post_json_to_ui("{\"type\":\"decision\",\"id\":" + json::escape_string(id->as_string()) +
                            ",\"ok\":" + (ok ? "true}" : "false}"));
        }
    } else if (type == "consumed") {
        std::int64_t ep = 0;
        if (json::as_int64(msg.find("epoch"), ep) && ep > 0) {
            glass_.mark_consumed(static_cast<std::uint64_t>(ep));
        }
    } else if (type == "usage") {
        if (otlp_.is_running()) {
            otlp_.stop();
        } else {
            otlp_.start(OtlpReceiver::kDefaultPort);
        }
        post_json_to_ui(std::string(R"({"type":"usage","on":)") + (otlp_.is_running() ? "true}" : "false}"));
        trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
    } else if (type == "clear" || type == "clearUsage") {
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            providers_.clear_history();
        }
        otlp_.clear();
        trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
    } else if (type == "external") {
        std::int64_t idx = -1;
        if (json::as_int64(msg.find("i"), idx)) {
            open_external_url(static_cast<int>(idx));
        }
    } else if (type == "guide") {
        open_local_doc(L"Guide.md");
    } else if (type == "usageGuide") {
        open_local_doc(L"Usage.md");
    } else if (type == "focusKeyInput") {
        if (hwnd_) SetForegroundWindow(hwnd_);
        if (webview_controller_) {
            webview_controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        post_json_to_ui(R"({"type":"keyInputFocused"})");
    } else if (type == "refresh") {
        std::int64_t idx = -1;
        if (json::as_int64(msg.find("i"), idx) && idx >= 0 && idx < 4) {
            trigger_async_refresh(static_cast<int>(idx));
        } else {
            trigger_async_refresh(-1);
        }
    } else if (type == "key") {
        const auto* v = msg.find("value");
        bool ok = false;
        if (v && v->is_string()) {
            std::lock_guard<std::mutex> lock(providers_mu_);
            ok = providers_.add_deepseek_account("", "auto", v->as_string());
        }
        post_json_to_ui(ok ? R"({"type":"saved","ok":true})" : R"({"type":"saved","ok":false})");
        if (ok) {
            push_state_to_ui();
            trigger_async_refresh(static_cast<int>(ipc::ProviderId::DeepSeek));
        }
    } else if (type == "addKey") {
        const auto* l = msg.find("label");
        const auto* ktype = msg.find("keyType");
        const auto* s = msg.find("secret");
        bool ok = false;
        if (s && s->is_string()) {
            std::lock_guard<std::mutex> lock(providers_mu_);
            ok = providers_.add_deepseek_account(
                (l && l->is_string()) ? l->as_string() : "",
                (ktype && ktype->is_string()) ? ktype->as_string() : "auto",
                s->as_string());
        }
        post_json_to_ui(ok ? R"({"type":"saved","ok":true})" : R"({"type":"saved","ok":false})");
        if (ok) {
            push_state_to_ui();
            trigger_async_refresh(static_cast<int>(ipc::ProviderId::DeepSeek));
        }
    } else if (type == "removeKey") {
        const auto* id = msg.find("id");
        if (id && id->is_string()) {
            {
                std::lock_guard<std::mutex> lock(providers_mu_);
                providers_.remove_deepseek_account(id->as_string());
            }
            push_state_to_ui();
            trigger_async_refresh(static_cast<int>(ipc::ProviderId::DeepSeek));
        }
    } else if (type == "forget") {
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            providers_.delete_deepseek_key();
        }
        push_state_to_ui();
    } else if (type == "claudeOauth") {
        const auto* tok = msg.find("token");
        bool ok = false;
        if (tok && tok->is_string()) {
            std::lock_guard<std::mutex> lock(providers_mu_);
            ok = providers_.save_claude_oauth_token(tok->as_string());
        }
        post_json_to_ui(ok ? R"({"type":"claudeOauthSaved","ok":true})" : R"({"type":"claudeOauthSaved","ok":false})");
        if (ok) {
            push_state_to_ui();
            trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
        }
    } else if (type == "forgetClaudeOauth") {
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            providers_.delete_claude_oauth_token();
        }
        push_state_to_ui();
        trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
    } else if (type == "relay") {
        const auto* u = msg.find("url");
        const auto* k = msg.find("key");
        bool ok = false;
        if (u && u->is_string() && k && k->is_string()) {
            std::lock_guard<std::mutex> lock(providers_mu_);
            ok = providers_.save_claude_relay(u->as_string(), k->as_string());
        }
        post_json_to_ui(ok ? R"({"type":"relaySaved","ok":true})" : R"({"type":"relaySaved","ok":false})");
        if (ok) {
            push_state_to_ui();
            trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
        }
    } else if (type == "forgetRelay") {
        {
            std::lock_guard<std::mutex> lock(providers_mu_);
            providers_.delete_claude_relay();
        }
        push_state_to_ui();
        trigger_async_refresh(static_cast<int>(ipc::ProviderId::ClaudeCode));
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
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) {
                post_json_to_ui(R"({"type":"close"})");
            }
            return 0;
        case WM_SIZE:
            if (webview_controller_) {
                RECT bounds{};
                GetClientRect(hwnd_, &bounds);
                webview_controller_->put_Bounds(bounds);
            }
            return 0;
        case WM_TIMER:
            if (wp == kRefreshTimerId) {
                trigger_async_refresh(-1);
            }
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK) {
                glass_.stop();
                post_json_to_ui(R"({"type":"optics","on":false,"epoch":0})");
            }
            return 0;
        case kMsgApprovalQueue: {
            std::string qjson;
            {
                std::lock_guard<std::mutex> lock(pending_mu_);
                qjson = std::move(pending_queue_json_);
            }
            if (!qjson.empty()) post_json_to_ui(qjson);
            return 0;
        }
        case kMsgGlassFrame:
            deliver_pending_glass_frame();
            return 0;
        case kMsgGlassError:
            post_json_to_ui(R"({"type":"glassError","on":false,"epoch":0,"error":true})");
            return 0;
        case kMsgProvidersUpdated:
            push_state_to_ui();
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
                    trigger_async_refresh(-1);
                    return 0;
                case kCmdApprovals:
                    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                    post_json_to_ui(R"({"type":"approvalCenter"})");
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
